AM_CPPFLAGS = -I$(top_srcdir)/src
AM_LDFLAGS = $(extraLDFLAGS)
LDADD    = ../libaiori.a $(extraLDADD)

if USE_NCMPI_AIORI
LDADD += -lpnetcdf
endif

if USE_S3_CURL_AIORI
LDADD += -lcurl -lcrypto
endif

# Add test here
TESTS = testlib testexample testrand testmdtestoutput test-summary-output.sh test-ior-exit.sh test-mdtest-summary.sh test-csv-output.sh test-byte-transfers.sh test-mmap-options.sh test-mmap-file-size.sh test-directives.sh testdirectivevalues testtestcopy test-script-inheritance.sh test-packet-type-output.sh test-random-permutation.sh
check_PROGRAMS = testlib testexample testrand testsummary testmdtestoutput testdirectivevalues testtestcopy
testexample_SOURCES  = example.c
testlib_SOURCES  = lib.c
testrand_SOURCES = rand.c

dist_check_SCRIPTS = test-mdtest-exit.py
TESTS += $(dist_check_SCRIPTS)

testsummary_SOURCES = summary.c
testmdtestoutput_SOURCES = mdtest-output.c
testdirectivevalues_SOURCES = directive-values.c
testtestcopy_SOURCES = test-copy.c
EXTRA_DIST = test-summary-output.sh test-summary-output.py test-ior-exit.sh test-ior-exit.py test-mdtest-summary.sh test-csv-output.sh test-csv-output.py test-byte-transfers.sh test-byte-transfers.py test-mmap-options.sh test-mmap-options.py test-mmap-file-size.sh test-mmap-file-size.py test-directives.sh test-directives.py test-script-inheritance.sh test-script-inheritance.py test-packet-type-output.sh test-packet-type-output.py test-random-permutation.sh test-random-permutation.py
