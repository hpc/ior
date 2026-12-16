#!/bin/bash

# Test script for more complex IOR functionality testing various patterns
# You can override the defaults by setting the variables before invoking the script, or simply set them here...
# Example: export IOR_EXTRA="-v -v -v"

ROOT=${0%/*}
TYPE="advanced"

source $ROOT/test-lib.sh

#stonewalling tests
IOR 2 -a DUMMY -w -O stoneWallingStatusFile=stonewall.log -O stoneWallingWearOut=1 -D 1 -t 1000 -b 1000 -s 15 -k
IOR 2 -a DUMMY -r -O stoneWallingStatusFile=stonewall.log -D 1 -t 1000 -b 1000 -s 30 -k # max 15 still!
IOR 2 -a DUMMY -r -O stoneWallingStatusFile=stonewall.log -t 1000 -b 1000 -s 30 -k

bash "$ROOT/mpiio-strided-stonewall-tests.sh" || ERRORS=$(($ERRORS + 1))

MDTEST 2 -I 20 -a DUMMY -W 1 -x stonewall-md.log -C
MDTEST 2 -I 20 -a DUMMY -x stonewall-md.log -T -v
MDTEST 2 -I 20 -a DUMMY -x stonewall-md.log -D -v

# Each level of a per-task tree must follow the phase's stride.
MDTEST 2 -a POSIX -u -N 1 -b 2 -z 1 -I 2 -w 16 -e 16 -X --warningAsErrors

# Regression: disabling phase barriers without stonewalling is valid.
MDTEST 2 -a DUMMY -F -B 1 -n 4

# Stonewalling still requires barriers, so -W and -B must fail.
WHAT="${IOR_MPIRUN} 2 ${IOR_BIN_DIR}/mdtest -a DUMMY -F -B 1 -W 5 -n 4 -d ${IOR_TMP}/mdest ${MDTEST_EXTRA}"
$WHAT 1>"${IOR_OUT}/test_out.$I" 2>&1
if [[ $? == 0 ]]; then
  echo "ERR  -W with -B should have been rejected but succeeded: $WHAT"
  ERRORS=$(($ERRORS + 1))
else
  echo "OK (expected failure)  $WHAT"
fi
I=$((${I}+1))

# Regression: rank 0 must still find its own items after collective creation.
MDTEST 2 -a POSIX -u -c -n 2 -w 16 -e 16 -X --warningAsErrors
# Collective creates and removes must follow the phase stride at every depth.
MDTEST 2 -a POSIX -u -c -N 1 -b 2 -z 1 -I 2 -w 16 -e 16 -X --warningAsErrors

# With -k, task 0 must create each file once, without a preceding touch.
MDTEST 2 -a POSIX -F -c -k -n 2 -C -T -r --warningAsErrors
MDTEST 2 -a POSIX -F -u -c -k -N 1 -b 2 -z 1 -I 2 -C -T -r --warningAsErrors

# Collective mknod has no per-task create phase to stonewall.
WHAT="${IOR_MPIRUN} 2 ${IOR_BIN_DIR}/mdtest -a POSIX -F -u -c -k -N 1 -n 2 -C -W 60 -d ${IOR_TMP}/mdest-limit ${MDTEST_EXTRA}"
if $WHAT >"${IOR_OUT}/test_out.$I" 2>&1 || ! grep -Fq -- '-c -k not compatible with -W' "${IOR_OUT}/test_out.$I"; then
  echo "ERR  expected collective mknod with stonewalling to be rejected: $WHAT"
  ERRORS=$(($ERRORS + 1))
fi
I=$((${I}+1))

#shared tests
IOR 2 -a POSIX -w -z -Y -e -i1 -m -t 100k -b 200k
IOR 2 -a POSIX -w -k -e -i1 -m -t 100k -b 200k
IOR 2 -a POSIX -r -z-k -e -i1 -m -t 100k -b 200k

#test mutually exclusive options
IOR 2 -a POSIX -w -z -k -e -i1 -m -t 100k -b 200k
IOR 2 -a POSIX -w -z -k -e -i1 -m -t 100k -b 200k
IOR 2 -a POSIX -w -Z -i1 -m -t 100k -b 100k -d 0.1

# Now set the num tasks per node to 1:
export IOR_FAKE_TASK_PER_NODES=1
IOR 2 -a POSIX -f $ROOT/bug-multi-node.conf

END
