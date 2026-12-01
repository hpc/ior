AM_LDFLAGS = $(extraLDFLAGS)
LDADD    = ../libaiori.a $(extraLDADD)

if USE_RADOS_AIORI
LDADD += -lrados
endif

# Add test here
TESTS = testlib testexample
check_PROGRAMS = $(TESTS)
testexample_SOURCES  = example.c
testlib_SOURCES  = lib.c
