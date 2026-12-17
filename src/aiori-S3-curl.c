/*
 * S3 I/O backend using libcurl and OpenSSL.
 *
 * Implements AWS Signature Version 4, range GET reads, and multipart uploads
 * for sequential writes.  Parallel multi-rank writes to a single shared object
 * are intentionally rejected because S3 objects do not support random writes.
 */

#ifdef HAVE_CONFIG_H
#  include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>

#include <curl/curl.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "ior.h"
#include "aiori.h"
#include "aiori-debug.h"
#include "utilities.h"


#define S3_CURL_MIN_PART_SIZE (5ULL * 1024ULL * 1024ULL)
#define S3_CURL_MAX_PART_SIZE (5ULL * 1024ULL * 1024ULL * 1024ULL)
#define S3_CURL_DEFAULT_PART_SIZE (16ULL * 1024ULL * 1024ULL)
#define S3_CURL_EMPTY_SHA256 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

static aiori_xfer_hint_t *hints = NULL;

typedef struct {
  char *access_key;
  char *secret_key;
  char *session_token;
  char *host;
  char *bucket_name;
  char *region;
  int use_ssl;
  int verify_ssl;
  int path_style;
  int timeout;
  long long part_size;
} s3_curl_options_t;

typedef struct {
  unsigned long long part_number;
  char *etag;
} s3_curl_part_t;

typedef struct {
  char *key;
  CURL *curl;
  int writable;
  int failed;
  int multipart_started;
  char *upload_id;
  unsigned char *part_buf;
  size_t part_len;
  size_t part_size;
  s3_curl_part_t *parts;
  size_t num_parts;
  size_t parts_capacity;
  unsigned long long write_offset;
} s3_curl_fd_t;

typedef struct {
  char *data;
  size_t len;
  size_t cap;
} dyn_buf_t;

typedef struct {
  const char *key;
  const char *value;
} query_param_t;

typedef struct {
  long long content_length;
  char *etag;
} resp_headers_t;

typedef struct {
  unsigned char *buf;
  size_t capacity;
  size_t received;
  int overflow;
} range_cb_data_t;


static void set_xfer_hints(aiori_xfer_hint_t * params) {
  hints = params;
}

static void *xmalloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) {
    ERR("S3-curl: out of memory");
  }
  return p;
}

static char *xstrdup(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = xmalloc(n);
  memcpy(p, s, n);
  return p;
}

static void buf_init(dyn_buf_t *b) {
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static void buf_free(dyn_buf_t *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static int buf_reserve(dyn_buf_t *b, size_t need) {
  if (need + 1 > b->cap) {
    size_t cap = b->cap ? b->cap : 128;
    while (cap < need + 1) {
      cap *= 2;
    }
    char *p = realloc(b->data, cap);
    if (!p) {
      return -1;
    }
    b->data = p;
    b->cap = cap;
  }
  return 0;
}

static int buf_append(dyn_buf_t *b, const void *data, size_t len) {
  if (buf_reserve(b, b->len + len) != 0) {
    return -1;
  }
  if (len) {
    memcpy(b->data + b->len, data, len);
  }
  b->len += len;
  b->data[b->len] = '\0';
  return 0;
}

static int buf_append_str(dyn_buf_t *b, const char *s) {
  return buf_append(b, s, strlen(s));
}

static int buf_appendf(dyn_buf_t *b, const char *fmt, ...) {
  va_list ap;
  va_list ap2;
  int needed;

  va_start(ap, fmt);
  va_copy(ap2, ap);
  needed = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (needed < 0) {
    va_end(ap2);
    return -1;
  }
  if (buf_reserve(b, b->len + (size_t) needed) != 0) {
    va_end(ap2);
    return -1;
  }
  vsnprintf(b->data + b->len, (size_t) needed + 1, fmt, ap2);
  va_end(ap2);
  b->len += (size_t) needed;
  return 0;
}

static char *strfmt(const char *fmt, ...) {
  va_list ap;
  va_list ap2;
  int needed;
  char *s;

  va_start(ap, fmt);
  va_copy(ap2, ap);
  needed = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (needed < 0) {
    va_end(ap2);
    return NULL;
  }
  s = xmalloc((size_t) needed + 1);
  vsnprintf(s, (size_t) needed + 1, fmt, ap2);
  va_end(ap2);
  return s;
}

static void hex_encode(const unsigned char *in, size_t len, char *out) {
  static const char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < len; i++) {
    out[2 * i] = digits[(in[i] >> 4) & 0xf];
    out[2 * i + 1] = digits[in[i] & 0xf];
  }
  out[2 * len] = '\0';
}

static char *sha256_hex(const unsigned char *data, size_t len) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;
  char *hex = xmalloc(EVP_MAX_MD_SIZE * 2 + 1);

  if (EVP_Digest(data ? (const void *) data : (const void *) "",
                 len, digest, &digest_len, EVP_sha256(), NULL) != 1) {
    free(hex);
    return NULL;
  }
  hex_encode(digest, digest_len, hex);
  return hex;
}

static void hmac_sha256(const unsigned char *key, size_t key_len,
                        const unsigned char *data, size_t data_len,
                        unsigned char out[EVP_MAX_MD_SIZE]) {
  unsigned int out_len = 0;
  HMAC(EVP_sha256(), key, (int) key_len, data, data_len, out, &out_len);
}

static char *uri_encode(const char *in, int encode_slash) {
  static const char hex[] = "0123456789ABCDEF";
  dyn_buf_t out;
  buf_init(&out);

  for (const unsigned char *p = (const unsigned char *) in; *p; p++) {
    unsigned char c = *p;
    int unreserved = ((c >= 'A' && c <= 'Z') ||
                      (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') ||
                      c == '-' || c == '_' || c == '.' || c == '~');
    if (unreserved || (c == '/' && !encode_slash)) {
      char ch = (char) c;
      buf_append(&out, &ch, 1);
    } else {
      char esc[3];
      esc[0] = '%';
      esc[1] = hex[(c >> 4) & 0xf];
      esc[2] = hex[c & 0xf];
      buf_append(&out, esc, 3);
    }
  }
  if (!out.data) {
    buf_append(&out, "", 0);
  }
  return out.data;
}

static int query_param_cmp(const void *a, const void *b) {
  const query_param_t *qa = a;
  const query_param_t *qb = b;
  int c = strcmp(qa->key, qb->key);
  if (c != 0) {
    return c;
  }
  return strcmp(qa->value, qb->value);
}

static char *build_query_string(const query_param_t *query) {
  size_t count = 0;
  query_param_t *encoded;
  dyn_buf_t out;

  if (!query) {
    return xstrdup("");
  }
  while (query[count].key != NULL) {
    count++;
  }
  if (count == 0) {
    return xstrdup("");
  }
  encoded = calloc(count, sizeof(*encoded));
  if (!encoded) {
    ERR("S3-curl: out of memory");
  }
  for (size_t i = 0; i < count; i++) {
    encoded[i].key = uri_encode(query[i].key, 1);
    encoded[i].value = uri_encode(query[i].value ? query[i].value : "", 1);
  }
  qsort(encoded, count, sizeof(*encoded), query_param_cmp);

  buf_init(&out);
  for (size_t i = 0; i < count; i++) {
    if (i) {
      buf_append_str(&out, "&");
    }
    buf_append_str(&out, encoded[i].key);
    buf_append_str(&out, "=");
    buf_append_str(&out, encoded[i].value);
  }
  for (size_t i = 0; i < count; i++) {
    free((void *) encoded[i].key);
    free((void *) encoded[i].value);
  }
  free(encoded);
  return out.data ? out.data : xstrdup("");
}

static char *endpoint_host(const s3_curl_options_t *o, int *use_ssl) {
  const char *raw = o->host;
  int ssl = o->use_ssl;

  if (!raw || !*raw) {
    raw = getenv("AWS_ENDPOINT_URL_S3");
  }
  if (!raw || !*raw) {
    raw = getenv("AWS_ENDPOINT_URL");
  }
  if (raw && strncasecmp(raw, "https://", 8) == 0) {
    ssl = 1;
    raw += 8;
  } else if (raw && strncasecmp(raw, "http://", 7) == 0) {
    ssl = 0;
    raw += 7;
  }
  if (!raw || !*raw) {
    const char *region = (o->region && *o->region) ? o->region : "us-east-1";
    raw = NULL;
    char *host = strfmt("s3.%s.amazonaws.com", region);
    *use_ssl = ssl;
    return host;
  }
  {
    char *host = xstrdup(raw);
    size_t n = strlen(host);
    while (n > 0 && host[n - 1] == '/') {
      host[--n] = '\0';
    }
    *use_ssl = ssl;
    return host;
  }
}

static int build_target(const s3_curl_options_t *o, const char *key,
                        const query_param_t *query, int *use_ssl,
                        char **url_out, char **host_out,
                        char **canonical_uri_out) {
  char *endpoint = endpoint_host(o, use_ssl);
  const char *bucket = (o->bucket_name && *o->bucket_name)
                       ? o->bucket_name : "test-bucket";
  const char *clean_key = key ? key : "";
  char *enc_bucket = uri_encode(bucket, 1);
  char *enc_key = NULL;
  char *host = NULL;
  char *path = NULL;
  char *query_str = NULL;
  dyn_buf_t url;

  while (*clean_key == '/') {
    clean_key++;
  }
  enc_key = uri_encode(clean_key, 0);
  if (o->path_style) {
    host = xstrdup(endpoint);
    if (*enc_key) {
      path = strfmt("/%s/%s", enc_bucket, enc_key);
    } else {
      path = strfmt("/%s/", enc_bucket);
    }
  } else {
    host = strfmt("%s.%s", bucket, endpoint);
    path = strfmt("/%s", enc_key);
  }
  query_str = build_query_string(query);
  buf_init(&url);
  buf_appendf(&url, "%s://%s%s", *use_ssl ? "https" : "http", host, path);
  if (query_str[0]) {
    buf_append_str(&url, "?");
    buf_append_str(&url, query_str);
  }

  *url_out = url.data;
  *host_out = host;
  *canonical_uri_out = path;
  free(endpoint);
  free(enc_bucket);
  free(enc_key);
  free(query_str);
  return 0;
}

static void resp_headers_init(resp_headers_t *h) {
  h->content_length = -1;
  h->etag = NULL;
}

static void resp_headers_free(resp_headers_t *h) {
  free(h->etag);
  h->etag = NULL;
}

static char *trim_dup(const char *s, size_t len) {
  while (len > 0 && (*s == ' ' || *s == '\t')) {
    s++;
    len--;
  }
  while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                     s[len - 1] == '\r' || s[len - 1] == '\n')) {
    len--;
  }
  char *out = xmalloc(len + 1);
  memcpy(out, s, len);
  out[len] = '\0';
  return out;
}

static size_t header_callback(char *buffer, size_t size, size_t nitems,
                              void *userdata) {
  resp_headers_t *h = userdata;
  size_t len = size * nitems;
  const char *line = buffer;
  const char *colon = memchr(line, ':', len);

  if (colon) {
    size_t name_len = (size_t) (colon - line);
    const char *value = colon + 1;
    size_t value_len = len - name_len - 1;
    if (name_len == 14 && strncasecmp(line, "Content-Length", 14) == 0) {
      char *val = trim_dup(value, value_len);
      h->content_length = strtoll(val, NULL, 10);
      free(val);
    } else if (name_len == 4 && strncasecmp(line, "ETag", 4) == 0) {
      free(h->etag);
      h->etag = trim_dup(value, value_len);
    }
  }
  return len;
}

static size_t dyn_write_callback(void *contents, size_t size, size_t nmemb,
                                 void *userdata) {
  dyn_buf_t *b = userdata;
  size_t len = size * nmemb;
  if (buf_append(b, contents, len) != 0) {
    return 0;
  }
  return len;
}

static size_t range_write_callback(void *contents, size_t size, size_t nmemb,
                                   void *userdata) {
  range_cb_data_t *r = userdata;
  size_t len = size * nmemb;
  if (r->received + len > r->capacity) {
    r->overflow = 1;
    return 0;
  }
  memcpy(r->buf + r->received, contents, len);
  r->received += len;
  return len;
}

static size_t discard_write_callback(void *contents, size_t size,
                                     size_t nmemb, void *userdata) {
  (void) contents;
  (void) userdata;
  return size * nmemb;
}

static void utc_times(char amz_date[17], char date_str[9]) {
  time_t now = time(NULL);
  struct tm tm;
  gmtime_r(&now, &tm);
  strftime(amz_date, 17, "%Y%m%dT%H%M%SZ", &tm);
  strftime(date_str, 9, "%Y%m%d", &tm);
}

static int s3_request(s3_curl_options_t *o, CURL *curl,
                      const char *method, const char *key,
                      const query_param_t *query,
                      const char *range_header,
                      const unsigned char *body, size_t body_len,
                      int allow_not_found,
                      dyn_buf_t *dyn_resp,
                      resp_headers_t *caller_headers,
                      unsigned char *range_buf, size_t range_len,
                      size_t *range_received) {
  int use_ssl = o->use_ssl;
  char *url = NULL;
  char *host = NULL;
  char *canonical_uri = NULL;
  char *query_str = NULL;
  char *payload_hash = NULL;
  char *canonical_headers = NULL;
  char *signed_headers = NULL;
  char *canonical_request = NULL;
  char *canonical_request_hash = NULL;
  char *scope = NULL;
  char *string_to_sign = NULL;
  char *authorization = NULL;
  char *host_header = NULL;
  char *date_header = NULL;
  char *sha_header = NULL;
  char *range_header_line = NULL;
  char *token_header = NULL;
  struct curl_slist *curl_headers = NULL;
  resp_headers_t hdr;
  range_cb_data_t range_cb;
  char amz_date[17];
  char date_str[9];
  unsigned char kDate[EVP_MAX_MD_SIZE];
  unsigned char kRegion[EVP_MAX_MD_SIZE];
  unsigned char kService[EVP_MAX_MD_SIZE];
  unsigned char kSigning[EVP_MAX_MD_SIZE];
  unsigned char signature_raw[EVP_MAX_MD_SIZE];
  char signature_hex[EVP_MAX_MD_SIZE * 2 + 1];
  int rc = -1;
  CURLcode res;
  long http_code = 0;
  char *region;

  /* Signed header list: sorted by lowercase name. */
  struct {
    const char *name;
    const char *value;
  } sh[5];
  size_t sh_count = 0;
  dyn_buf_t ch;
  dyn_buf_t shbuf;

  resp_headers_init(&hdr);
  if (range_received) {
    *range_received = 0;
  }
  if (dyn_resp) {
    dyn_resp->len = 0;
    if (dyn_resp->data) {
      dyn_resp->data[0] = '\0';
    }
  }

  utc_times(amz_date, date_str);
  payload_hash = sha256_hex(body, body_len);
  if (!payload_hash) {
    goto cleanup;
  }
  build_target(o, key, query, &use_ssl, &url, &host, &canonical_uri);
  query_str = build_query_string(query);
  region = (o->region && *o->region) ? o->region : "us-east-1";

  sh[sh_count].name = "host";
  sh[sh_count].value = host;
  sh_count++;
  if (range_header) {
    sh[sh_count].name = "range";
    sh[sh_count].value = range_header;
    sh_count++;
  }
  sh[sh_count].name = "x-amz-content-sha256";
  sh[sh_count].value = payload_hash;
  sh_count++;
  sh[sh_count].name = "x-amz-date";
  sh[sh_count].value = amz_date;
  sh_count++;
  if (o->session_token && *o->session_token) {
    sh[sh_count].name = "x-amz-security-token";
    sh[sh_count].value = o->session_token;
    sh_count++;
  }
  for (size_t i = 1; i < sh_count; i++) {
    for (size_t j = i; j > 0 &&
                        strcmp(sh[j - 1].name, sh[j].name) > 0; j--) {
      const char *tn = sh[j - 1].name;
      const char *tv = sh[j - 1].value;
      sh[j - 1].name = sh[j].name;
      sh[j - 1].value = sh[j].value;
      sh[j].name = tn;
      sh[j].value = tv;
    }
  }
  buf_init(&ch);
  buf_init(&shbuf);
  for (size_t i = 0; i < sh_count; i++) {
    buf_appendf(&ch, "%s:%s\n", sh[i].name, sh[i].value);
    if (i) {
      buf_append_str(&shbuf, ";");
    }
    buf_append_str(&shbuf, sh[i].name);
  }
  canonical_headers = ch.data;
  signed_headers = shbuf.data;

  {
    dyn_buf_t cr;
    const char *access = (o->access_key && *o->access_key)
                         ? o->access_key : "";
    const char *secret = (o->secret_key && *o->secret_key)
                         ? o->secret_key : "";
    unsigned char secret_key[512];
    size_t secret_len;
    char *credential;

    buf_init(&cr);
    buf_appendf(&cr, "%s\n%s\n%s\n%s\n%s\n%s",
                method, canonical_uri,
                query_str ? query_str : "", canonical_headers,
                signed_headers, payload_hash);
    canonical_request = cr.data;
    canonical_request_hash = sha256_hex((const unsigned char *) canonical_request,
                                        strlen(canonical_request));
    if (!canonical_request_hash) {
      goto cleanup;
    }
    scope = strfmt("%s/%s/s3/aws4_request", date_str, region);
    string_to_sign = strfmt("AWS4-HMAC-SHA256\n%s\n%s\n%s",
                            amz_date, scope, canonical_request_hash);

    secret_len = (size_t) snprintf((char *) secret_key, sizeof(secret_key),
                                   "AWS4%s", secret);
    if (secret_len >= sizeof(secret_key)) {
      free(string_to_sign);
      string_to_sign = NULL;
      goto cleanup;
    }
    hmac_sha256(secret_key, secret_len,
                (const unsigned char *) date_str, strlen(date_str), kDate);
    hmac_sha256(kDate, 32, (const unsigned char *) region, strlen(region),
                kRegion);
    hmac_sha256(kRegion, 32, (const unsigned char *) "s3", 2, kService);
    hmac_sha256(kService, 32,
                (const unsigned char *) "aws4_request", 12, kSigning);
    hmac_sha256(kSigning, 32,
                (const unsigned char *) string_to_sign, strlen(string_to_sign),
                signature_raw);
    hex_encode(signature_raw, 32, signature_hex);
    credential = strfmt("%s/%s", access, scope);
    authorization = strfmt(
        "Authorization: AWS4-HMAC-SHA256 Credential=%s, SignedHeaders=%s, Signature=%s",
        credential, signed_headers, signature_hex);
    free(credential);

    host_header = strfmt("Host: %s", host);
    date_header = strfmt("x-amz-date: %s", amz_date);
    sha_header = strfmt("x-amz-content-sha256: %s", payload_hash);
    if (range_header) {
      range_header_line = strfmt("Range: %s", range_header);
    }
    if (o->session_token && *o->session_token) {
      token_header = strfmt("x-amz-security-token: %s", o->session_token);
    }
    curl_headers = curl_slist_append(curl_headers, host_header);
    curl_headers = curl_slist_append(curl_headers, date_header);
    curl_headers = curl_slist_append(curl_headers, sha_header);
    if (range_header_line) {
      curl_headers = curl_slist_append(curl_headers, range_header_line);
    }
    if (token_header) {
      curl_headers = curl_slist_append(curl_headers, token_header);
    }
    curl_headers = curl_slist_append(curl_headers, authorization);
    curl_headers = curl_slist_append(curl_headers, "Expect:");
    curl_headers = curl_slist_append(curl_headers, "Content-Type:");
  }

  curl_easy_reset(curl);
  curl_easy_setopt(curl, CURLOPT_URL, url);
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, curl_headers);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_callback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hdr);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, o->verify_ssl ? 1L : 0L);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, o->verify_ssl ? 2L : 0L);
  if (o->timeout > 0) {
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long) o->timeout);
  }

  if (strcmp(method, "HEAD") == 0) {
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, NULL);
  } else if (strcmp(method, "GET") == 0) {
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    if (range_buf) {
      range_cb.buf = range_buf;
      range_cb.capacity = range_len;
      range_cb.received = 0;
      range_cb.overflow = 0;
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, range_write_callback);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, &range_cb);
    } else if (dyn_resp) {
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, dyn_write_callback);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, dyn_resp);
    } else {
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write_callback);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, NULL);
    }
  } else {
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
    if (body_len > 0 || strcmp(method, "PUT") == 0 ||
        strcmp(method, "POST") == 0) {
      curl_easy_setopt(curl, CURLOPT_POSTFIELDS,
                       body ? (const char *) body : "");
      curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                       (curl_off_t) body_len);
    }
    if (dyn_resp) {
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, dyn_write_callback);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, dyn_resp);
    } else {
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write_callback);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, NULL);
    }
  }

  res = curl_easy_perform(curl);
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
  if (hdr.content_length < 0) {
    curl_off_t cl = -1;
    if (curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &cl) ==
        CURLE_OK && cl >= 0) {
      hdr.content_length = (long long) cl;
    }
  }
  if (res == CURLE_OK &&
      ((http_code >= 200 && http_code < 300) ||
       (allow_not_found && http_code == 404))) {
    rc = 0;
    if (range_buf && range_received) {
      *range_received = range_cb.received;
      if (range_cb.overflow) {
        WARNF("S3-curl: response exceeded requested range size on %s", key);
        rc = -1;
      }
    }
  } else {
    const char *body_msg = (dyn_resp && dyn_resp->data) ? dyn_resp->data : "";
    WARNF("S3-curl %s %s failed: %s (HTTP %ld) %.200s",
          method, key ? key : "", curl_easy_strerror(res), http_code,
          body_msg);
    rc = -1;
  }
  if (caller_headers) {
    caller_headers->content_length = hdr.content_length;
    caller_headers->etag = hdr.etag;
    hdr.etag = NULL;
  }

cleanup:
  if (curl_headers) curl_slist_free_all(curl_headers);
  resp_headers_free(&hdr);
  free(url);
  free(host);
  free(canonical_uri);
  free(query_str);
  free(payload_hash);
  free(canonical_headers);
  free(signed_headers);
  free(canonical_request);
  free(canonical_request_hash);
  free(scope);
  free(string_to_sign);
  free(authorization);
  free(host_header);
  free(date_header);
  free(sha_header);
  free(range_header_line);
  free(token_header);
  return rc;
}

static CURL *new_curl_handle(void) {
  CURL *curl = curl_easy_init();
  if (!curl) {
    WARN("S3-curl: curl_easy_init() failed");
  }
  return curl;
}

static void free_parts(s3_curl_fd_t *fd) {
  for (size_t i = 0; i < fd->num_parts; i++) {
    free(fd->parts[i].etag);
  }
  free(fd->parts);
  fd->parts = NULL;
  fd->num_parts = 0;
  fd->parts_capacity = 0;
}

static int add_part(s3_curl_fd_t *fd, unsigned long long number,
                    char *etag) {
  if (fd->num_parts == fd->parts_capacity) {
    size_t new_cap = fd->parts_capacity ? fd->parts_capacity * 2 : 16;
    s3_curl_part_t *new_parts = realloc(fd->parts, new_cap * sizeof(*new_parts));
    if (!new_parts) {
      return -1;
    }
    fd->parts = new_parts;
    fd->parts_capacity = new_cap;
  }
  fd->parts[fd->num_parts].part_number = number;
  fd->parts[fd->num_parts].etag = etag;
  fd->num_parts++;
  return 0;
}

static char *xml_tag_text(const char *xml, const char *tag) {
  char *open = strfmt("<%s>", tag);
  char *close = strfmt("</%s>", tag);
  const char *start = strstr(xml, open);
  const char *end;
  char *result = NULL;

  if (start) {
    start += strlen(open);
    end = strstr(start, close);
    if (end) {
      result = trim_dup(start, (size_t) (end - start));
    }
  }
  free(open);
  free(close);
  return result;
}

static int start_multipart(s3_curl_fd_t *fd, s3_curl_options_t *o) {
  query_param_t query[] = {
    {"uploads", ""},
    {NULL, NULL}
  };
  dyn_buf_t resp;
  int rc;

  buf_init(&resp);
  rc = s3_request(o, fd->curl, "POST", fd->key, query,
                  NULL, NULL, 0, 0, &resp, NULL, NULL, 0, NULL);
  if (rc != 0) {
    buf_free(&resp);
    return -1;
  }
  fd->upload_id = xml_tag_text(resp.data ? resp.data : "", "UploadId");
  buf_free(&resp);
  if (!fd->upload_id || !*fd->upload_id) {
    WARN("S3-curl: multipart initiate response did not contain UploadId");
    free(fd->upload_id);
    fd->upload_id = NULL;
    return -1;
  }
  fd->part_size = (size_t) o->part_size;
  fd->part_buf = malloc(fd->part_size);
  if (!fd->part_buf) {
    WARN("S3-curl: failed to allocate multipart buffer");
    free(fd->upload_id);
    fd->upload_id = NULL;
    return -1;
  }
  fd->part_len = 0;
  fd->multipart_started = 1;
  return 0;
}

static int upload_part(s3_curl_fd_t *fd, s3_curl_options_t *o,
                       const unsigned char *data, size_t len) {
  unsigned long long part_number = fd->num_parts + 1;
  char number_str[32];
  query_param_t query[] = {
    {"partNumber", number_str},
    {"uploadId", fd->upload_id},
    {NULL, NULL}
  };
  resp_headers_t hdr;
  int rc;

  snprintf(number_str, sizeof(number_str), "%llu", part_number);
  resp_headers_init(&hdr);
  rc = s3_request(o, fd->curl, "PUT", fd->key, query, NULL,
                  data, len, 0, NULL, &hdr, NULL, 0, NULL);
  if (rc != 0) {
    resp_headers_free(&hdr);
    return -1;
  }
  if (!hdr.etag || !*hdr.etag) {
    WARN("S3-curl: UploadPart response missing ETag");
    resp_headers_free(&hdr);
    return -1;
  }
  if (add_part(fd, part_number, hdr.etag) != 0) {
    resp_headers_free(&hdr);
    return -1;
  }
  hdr.etag = NULL;
  resp_headers_free(&hdr);
  return 0;
}

static void abort_multipart(s3_curl_fd_t *fd, s3_curl_options_t *o) {
  if (!fd->multipart_started || !fd->upload_id) {
    return;
  }
  {
    query_param_t query[] = {
      {"uploadId", fd->upload_id},
      {NULL, NULL}
    };
    s3_request(o, fd->curl, "DELETE", fd->key, query,
               NULL, NULL, 0, 1, NULL, NULL, NULL, 0, NULL);
  }
  free(fd->upload_id);
  fd->upload_id = NULL;
  fd->multipart_started = 0;
}

static int complete_multipart(s3_curl_fd_t *fd, s3_curl_options_t *o) {
  query_param_t query[] = {
    {"uploadId", fd->upload_id},
    {NULL, NULL}
  };
  dyn_buf_t xml;
  int rc = -1;

  if (fd->part_len > 0) {
    if (upload_part(fd, o, fd->part_buf, fd->part_len) != 0) {
      return -1;
    }
    fd->part_len = 0;
  }
  if (fd->num_parts == 0) {
    return -1;
  }
  buf_init(&xml);
  buf_append_str(&xml, "<CompleteMultipartUpload>");
  for (size_t i = 0; i < fd->num_parts; i++) {
    buf_appendf(&xml,
                "<Part><PartNumber>%llu</PartNumber><ETag>%s</ETag></Part>",
                fd->parts[i].part_number, fd->parts[i].etag);
  }
  buf_append_str(&xml, "</CompleteMultipartUpload>");
  rc = s3_request(o, fd->curl, "POST", fd->key, query, NULL,
                  (const unsigned char *) xml.data, xml.len,
                  0, NULL, NULL, NULL, 0, NULL);
  buf_free(&xml);
  if (rc == 0) {
    free(fd->upload_id);
    fd->upload_id = NULL;
    fd->multipart_started = 0;
  }
  return rc;
}

static int put_empty_object(s3_curl_fd_t *fd, s3_curl_options_t *o) {
  return s3_request(o, fd->curl, "PUT", fd->key, NULL, NULL,
                    NULL, 0, 0, NULL, NULL, NULL, 0, NULL);
}

static int s3_curl_head_object(s3_curl_options_t *o, const char *key,
                               long long *length) {
  CURL *curl = new_curl_handle();
  resp_headers_t hdr;
  int rc;

  if (!curl) {
    return -1;
  }
  resp_headers_init(&hdr);
  rc = s3_request(o, curl, "HEAD", key, NULL, NULL, NULL, 0, 0,
                  NULL, &hdr, NULL, 0, NULL);
  if (rc == 0 && length) {
    *length = hdr.content_length;
  }
  resp_headers_free(&hdr);
  curl_easy_cleanup(curl);
  return rc;
}

static int S3_curl_check_params(aiori_mod_opt_t * options) {
  s3_curl_options_t *o = (s3_curl_options_t *) options;

  if (!o->access_key) {
    o->access_key = getenv("AWS_ACCESS_KEY_ID");
  }
  if (!o->secret_key) {
    o->secret_key = getenv("AWS_SECRET_ACCESS_KEY");
  }
  if (!o->session_token) {
    o->session_token = getenv("AWS_SESSION_TOKEN");
  }
  if (!o->region || !*o->region) {
    o->region = getenv("AWS_REGION");
    if (!o->region || !*o->region) {
      o->region = getenv("AWS_DEFAULT_REGION");
    }
    if (!o->region || !*o->region) {
      o->region = "us-east-1";
    }
  }
  if (!o->host || !*o->host) {
    o->host = getenv("AWS_ENDPOINT_URL_S3");
    if (!o->host || !*o->host) {
      o->host = getenv("AWS_ENDPOINT_URL");
    }
  }
  if (!o->access_key || !*o->access_key) {
    ERR("S3-curl: access key not specified (use --S3-curl.access-key or AWS_ACCESS_KEY_ID)");
    return 1;
  }
  if (!o->secret_key || !*o->secret_key) {
    ERR("S3-curl: secret key not specified (use --S3-curl.secret-key or AWS_SECRET_ACCESS_KEY)");
    return 1;
  }
  if (!o->bucket_name || !*o->bucket_name) {
    ERR("S3-curl: bucket not specified");
    return 1;
  }
  if (o->part_size < (long long) S3_CURL_MIN_PART_SIZE ||
      o->part_size > (long long) S3_CURL_MAX_PART_SIZE) {
    ERR("S3-curl: part size must be between 5 MiB and 5 GiB");
    return 1;
  }
  return 0;
}

static option_help * S3_curl_options(aiori_mod_opt_t ** init_backend_options,
                                     aiori_mod_opt_t * init_values) {
  s3_curl_options_t *o = malloc(sizeof(s3_curl_options_t));
  option_help h [] = {
    {0, "S3-curl.bucket", "Name of the S3 bucket", OPTION_OPTIONAL_ARGUMENT, 's', & o->bucket_name},
    {0, "S3-curl.access-key", "AWS Access Key ID", OPTION_OPTIONAL_ARGUMENT, 's', & o->access_key},
    {0, "S3-curl.secret-key", "AWS Secret Access Key", OPTION_OPTIONAL_ARGUMENT, 's', & o->secret_key},
    {0, "S3-curl.session-token", "AWS Session Token", OPTION_OPTIONAL_ARGUMENT, 's', & o->session_token},
    {0, "S3-curl.host", "S3 endpoint hostname (optional scheme)", OPTION_OPTIONAL_ARGUMENT, 's', & o->host},
    {0, "S3-curl.region", "AWS region", OPTION_OPTIONAL_ARGUMENT, 's', & o->region},
    {0, "S3-curl.use-ssl", "Use HTTPS (default: true)", OPTION_FLAG, 'd', & o->use_ssl},
    {0, "S3-curl.verify-ssl", "Verify SSL certificates (default: true)", OPTION_FLAG, 'd', & o->verify_ssl},
    {0, "S3-curl.path-style", "Use path-style bucket addressing (default: true)", OPTION_FLAG, 'd', & o->path_style},
    {0, "S3-curl.timeout", "Request timeout in seconds (0 disables, default: 60)", OPTION_OPTIONAL_ARGUMENT, 'd', & o->timeout},
    {0, "S3-curl.part-size", "Multipart upload part size (default: 16m)", OPTION_OPTIONAL_ARGUMENT, 'l', & o->part_size},
    LAST_OPTION
  };
  option_help * help = malloc(sizeof(h));

  if (init_values != NULL) {
    memcpy(o, init_values, sizeof(s3_curl_options_t));
  } else {
    memset(o, 0, sizeof(s3_curl_options_t));
    o->bucket_name = "test-bucket";
    o->use_ssl = 1;
    o->verify_ssl = 1;
    o->path_style = 1;
    o->timeout = 60;
    o->part_size = (long long) S3_CURL_DEFAULT_PART_SIZE;
  }
  *init_backend_options = (aiori_mod_opt_t *) o;
  memcpy(help, h, sizeof(h));
  return help;
}

static void S3_curl_initialize(aiori_mod_opt_t * options) {
  (void) options;
  curl_global_init(CURL_GLOBAL_ALL);
}

static void S3_curl_finalize(aiori_mod_opt_t * options) {
  (void) options;
  curl_global_cleanup();
}

static aiori_fd_t *S3_curl_Create(char *testFileName, int iorflags,
                                  aiori_mod_opt_t * options) {
  s3_curl_fd_t *fd;
  int writable = (iorflags & (IOR_WRONLY | IOR_RDWR | IOR_CREAT | IOR_TRUNC)) != 0;

  if (S3_curl_check_params(options) != 0) {
    return NULL;
  }
  if (writable && hints && hints->numTasks > 1 && !hints->filePerProc) {
    ERR("S3-curl: parallel multi-rank writes to a shared object are not supported; use -F/--filePerProc");
  }
  fd = calloc(1, sizeof(*fd));
  if (!fd) {
    return NULL;
  }
  fd->key = xstrdup(testFileName);
  fd->curl = new_curl_handle();
  if (!fd->curl) {
    free(fd->key);
    free(fd);
    return NULL;
  }
  fd->writable = writable;
  return (aiori_fd_t *) fd;
}

static aiori_fd_t *S3_curl_Open(char *testFileName, int flags,
                                aiori_mod_opt_t * options) {
  s3_curl_fd_t *fd;
  int writable = (flags & (IOR_WRONLY | IOR_RDWR)) != 0;

  if (S3_curl_check_params(options) != 0) {
    return NULL;
  }
  if (writable && hints && hints->numTasks > 1 && !hints->filePerProc) {
    ERR("S3-curl: parallel multi-rank writes to a shared object are not supported; use -F/--filePerProc");
  }
  if (!writable) {
    if (s3_curl_head_object((s3_curl_options_t *) options,
                            testFileName, NULL) != 0) {
      WARNF("S3-curl: object not found: %s", testFileName);
      return NULL;
    }
  }
  fd = calloc(1, sizeof(*fd));
  if (!fd) {
    return NULL;
  }
  fd->key = xstrdup(testFileName);
  fd->curl = new_curl_handle();
  if (!fd->curl) {
    free(fd->key);
    free(fd);
    return NULL;
  }
  fd->writable = writable;
  return (aiori_fd_t *) fd;
}

static void S3_curl_Close(aiori_fd_t *afd, aiori_mod_opt_t * options) {
  s3_curl_fd_t *fd = (s3_curl_fd_t *) afd;
  s3_curl_options_t *o = (s3_curl_options_t *) options;

  if (!fd) {
    return;
  }
  if (fd->writable) {
    if (fd->failed && fd->multipart_started) {
      abort_multipart(fd, o);
    } else if (fd->multipart_started) {
      if (complete_multipart(fd, o) != 0) {
        WARNF("S3-curl: failed to complete multipart upload for %s", fd->key);
        abort_multipart(fd, o);
      }
    } else if (put_empty_object(fd, o) != 0) {
      WARNF("S3-curl: failed to create empty object %s", fd->key);
    }
  }
  free(fd->part_buf);
  fd->part_buf = NULL;
  free(fd->upload_id);
  fd->upload_id = NULL;
  free_parts(fd);
  if (fd->curl) {
    curl_easy_cleanup(fd->curl);
  }
  free(fd->key);
  free(fd);
}

static void S3_curl_Delete(char *testFileName, aiori_mod_opt_t * options) {
  s3_curl_options_t *o = (s3_curl_options_t *) options;
  CURL *curl;

  if (S3_curl_check_params(options) != 0) {
    return;
  }
  curl = new_curl_handle();
  if (!curl) {
    return;
  }
  s3_request(o, curl, "DELETE", testFileName, NULL, NULL,
             NULL, 0, 1, NULL, NULL, NULL, 0, NULL);
  curl_easy_cleanup(curl);
}

static IOR_offset_t S3_curl_Xfer(int access, aiori_fd_t *file,
                                 IOR_size_t * buffer, IOR_offset_t length,
                                 IOR_offset_t offset,
                                 aiori_mod_opt_t * options) {
  s3_curl_fd_t *fd = (s3_curl_fd_t *) file;
  s3_curl_options_t *o = (s3_curl_options_t *) options;

  if (!fd || !fd->key) {
    return -1;
  }
  if (access == WRITE) {
    const unsigned char *src = (const unsigned char *) buffer;
    size_t remaining = (size_t) length;

    if (!fd->writable) {
      WARNF("S3-curl: write on read-only object %s", fd->key);
      return -1;
    }
    if ((unsigned long long) offset != fd->write_offset) {
      WARNF("S3-curl: non-sequential write at offset %llu (expected %llu) for %s; S3 objects do not support random writes",
            (unsigned long long) offset, fd->write_offset, fd->key);
      fd->failed = 1;
      return -1;
    }
    if (!fd->multipart_started) {
      if (start_multipart(fd, o) != 0) {
        fd->failed = 1;
        return -1;
      }
    }
    while (remaining > 0) {
      size_t space = fd->part_size - fd->part_len;
      size_t take = remaining < space ? remaining : space;
      memcpy(fd->part_buf + fd->part_len, src, take);
      fd->part_len += take;
      src += take;
      remaining -= take;
      if (fd->part_len == fd->part_size) {
        if (upload_part(fd, o, fd->part_buf, fd->part_len) != 0) {
          fd->failed = 1;
          return -1;
        }
        fd->part_len = 0;
      }
    }
    fd->write_offset += (unsigned long long) length;
    return length;
  } else {
    char range[64];
    size_t received = 0;
    int rc;

    if (length <= 0) {
      return 0;
    }
    snprintf(range, sizeof(range), "bytes=%llu-%llu",
             (unsigned long long) offset,
             (unsigned long long) offset + (unsigned long long) length - 1);
    rc = s3_request(o, fd->curl, "GET", fd->key, NULL, range,
                    NULL, 0, 0, NULL, NULL,
                    (unsigned char *) buffer, (size_t) length, &received);
    if (rc != 0) {
      return -1;
    }
    return (IOR_offset_t) received;
  }
}

static void S3_curl_Fsync(aiori_fd_t *fd, aiori_mod_opt_t * options) {
  (void) fd;
  (void) options;
}

static char *S3_curl_getVersion(void) {
  return "2.0";
}

static IOR_offset_t S3_curl_GetFileSize(aiori_mod_opt_t * options,
                                        char *testFileName) {
  long long length = 0;

  if (S3_curl_check_params(options) != 0) {
    return 0;
  }
  if (s3_curl_head_object((s3_curl_options_t *) options, testFileName,
                          &length) != 0 || length < 0) {
    return 0;
  }
  return (IOR_offset_t) length;
}

static int S3_curl_statfs(const char *path, ior_aiori_statfs_t *stat,
                          aiori_mod_opt_t * options) {
  (void) path;
  (void) options;
  if (!stat) {
    return -1;
  }
  stat->f_bsize = 1;
  stat->f_blocks = 1;
  stat->f_bfree = 1;
  stat->f_bavail = 1;
  stat->f_files = 1;
  stat->f_ffree = 1;
  return 0;
}

static int S3_curl_mkdir(const char *path, mode_t mode,
                         aiori_mod_opt_t * options) {
  (void) path;
  (void) mode;
  (void) options;
  return 0;
}

static int S3_curl_rmdir(const char *path, aiori_mod_opt_t * options) {
  (void) path;
  (void) options;
  return 0;
}

static int S3_curl_access(const char *path, int mode,
                          aiori_mod_opt_t * options) {
  (void) mode;
  if (S3_curl_check_params(options) != 0) {
    return -1;
  }
  return s3_curl_head_object((s3_curl_options_t *) options, path, NULL);
}

static int S3_curl_stat(const char *path, struct stat *buf,
                        aiori_mod_opt_t * options) {
  long long length = 0;

  if (!buf || S3_curl_check_params(options) != 0) {
    return -1;
  }
  if (s3_curl_head_object((s3_curl_options_t *) options, path, &length) != 0) {
    return -1;
  }
  memset(buf, 0, sizeof(*buf));
  buf->st_size = (off_t) length;
  buf->st_mode = S_IFREG | 0644;
  return 0;
}

static int S3_curl_rename(const char *oldpath, const char *newpath,
                          aiori_mod_opt_t * options) {
  (void) oldpath;
  (void) newpath;
  (void) options;
  return -1;
}

static void S3_curl_sync(aiori_mod_opt_t * options) {
  (void) options;
}

ior_aiori_t s3_curl_aiori = {
  .name = "S3-curl",
  .name_legacy = NULL,
  .create = S3_curl_Create,
  .open = S3_curl_Open,
  .xfer = S3_curl_Xfer,
  .close = S3_curl_Close,
  .remove = S3_curl_Delete,
  .xfer_hints = set_xfer_hints,
  .get_version = S3_curl_getVersion,
  .fsync = S3_curl_Fsync,
  .get_file_size = S3_curl_GetFileSize,
  .statfs = S3_curl_statfs,
  .mkdir = S3_curl_mkdir,
  .rmdir = S3_curl_rmdir,
  .rename = S3_curl_rename,
  .access = S3_curl_access,
  .stat = S3_curl_stat,
  .initialize = S3_curl_initialize,
  .finalize = S3_curl_finalize,
  .get_options = S3_curl_options,
  .check_params = S3_curl_check_params,
  .sync = S3_curl_sync,
  .enable_mdtest = false
};
