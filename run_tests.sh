#!/bin/sh
# Chạy toàn bộ bộ test của sbpipe. Mã thoát 0 khi và chỉ khi mọi test đều đạt.
#
#   sudo ./run_tests.sh                     # máy ảo Ubuntu: tự biên dịch rồi chạy
#   ./run_tests.sh --no-build               # trong QEMU: dùng file đã biên dịch chéo
#   Biến môi trường: STRESS=65 (giây)  CAPS="64 100 65536"  KO=driver/sbpipe.ko
#                    TIDS=R1,C3 (chỉ chạy vài test C)  SEED=0x...  LIMIT=40 (trần hạn giờ mỗi test)
cd "$(dirname "$0")" || exit 2
STRESS=${STRESS:-65}; CAPS=${CAPS-64 100 65536}; KO=${KO:-driver/sbpipe.ko}
SEED=${SEED:-0x5b91e0}
fails=0; total=0; failed_ids=

[ "$(id -u)" = 0 ] || { echo "Can quyen root"; exit 2; }
[ "$(nproc)" -ge 2 ] || { echo "De yeu cau nhieu hon 1 CPU"; exit 2; }
if [ "$1" != --no-build ]; then
	make -C driver && make -C tests || exit 2
fi

result() { # $1=0|1  $2=mã  $3=mô tả
	total=$((total + 1))
	if [ "$1" = 0 ]; then echo "ok - $2 $3"; else
		echo "not ok - $2 $3"; fails=$((fails + 1)); failed_ids="$failed_ids $2"; fi
}
suite() { # $1=nhãn, còn lại là tham số cho sbtest
	label=$1; shift
	tests/sbtest -r "$SEED" ${TIDS:+-t $TIDS} ${LIMIT:+-l $LIMIT} "$@" > /tmp/suite.out 2>&1 & pid=$!
	tail -f /tmp/suite.out 2>/dev/null & tp=$!
	wait $pid; rc=$?; sleep 1; kill $tp 2>/dev/null; wait $tp 2>/dev/null
	n=$(grep -c '^ok \|^not ok ' /tmp/suite.out); b=$(grep -c '^not ok ' /tmp/suite.out)
	total=$((total + n)); fails=$((fails + b))
	failed_ids="$failed_ids $(sed -n 's/^not ok [0-9]* - \([A-Z0-9]*\) .*/\1/p' /tmp/suite.out | tr '\n' ' ')"
	[ $rc = 0 ] || [ "$b" -gt 0 ] || result 1 "$label" "sbtest thoat ma $rc"
}
loaded() { grep -q '^sbpipe ' /proc/modules; }
gone() { # không còn dấu vết nào của module
	! loaded && [ ! -e /dev/sbpipe0 ] && [ ! -e /dev/sbpipe1 ] &&
	[ ! -e /sys/class/sbpipe ] && [ ! -e /sys/module/sbpipe ] &&
	! grep -q sbpipe /proc/devices
}
gone_soon() { try=0; while ! gone; do try=$((try + 1)); [ $try -gt 30 ] && return 1; sleep 0.1; done; }

MARK="sbpipe-test-$$-$(date +%s)"
loaded && { rmmod sbpipe || exit 2; }
echo "$MARK" > /dev/kmsg
[ -e /sys/kernel/debug/kmemleak ] || mount -t debugfs none /sys/kernel/debug 2>/dev/null
LEAK=/sys/kernel/debug/kmemleak
[ -e $LEAK ] && { sleep 6; echo scan > $LEAK; echo clear > $LEAK; }

echo "# $(date -u '+%Y-%m-%d %H:%M:%S') UTC | $(uname -srm) | $(nproc) CPU | stress ${STRESS}s"
echo "# nen: $(uname -v)"

echo "## 1. capacity mac dinh"
insmod "$KO" || exit 2
[ "$(cat /sys/module/sbpipe/parameters/capacity)" = 4096 ]; result $? S3 "[CT3] capacity mac dinh la 4096"
suite default -s "$STRESS"

echo "## 2. vong doi module"
sleep 30 3</dev/sbpipe0 & holder=$!
sleep 1
msg=$(rmmod sbpipe 2>&1); rc=$?
echo "#   rmmod khi file dang mo: ma $rc, '$msg'"
[ $rc != 0 ] && loaded && [ -c /dev/sbpipe0 ] && [ -c /dev/sbpipe1 ]
result $? L1 "[HV11] rmmod bi tu choi khi file dang mo"
kill $holder 2>/dev/null; wait $holder 2>/dev/null
loaded && rmmod sbpipe
gone_soon; result $? L2 "[HV11] dong file roi rmmod: khong con module, node, class, major"

bad=0
for c in 0 63 16777217 -1 abc; do
	if insmod "$KO" capacity=$c 2>/dev/null; then echo "#   capacity=$c lai duoc nhan"; bad=1; rmmod sbpipe; fi
	gone_soon || bad=1
done
result $bad S4 "[CT3] capacity khong hop le bi tu choi, khong de lai gi"

bad=0; i=0
while [ $i -lt 20 ]; do
	insmod "$KO" capacity=$((64 + i * 777)) || bad=1
	echo du-lieu-con-sot > /dev/sbpipe1 || bad=1
	rmmod sbpipe || bad=1; gone_soon || bad=1
	i=$((i + 1))
done
if [ -e $LEAK ]; then
	sleep 6; echo scan > $LEAK; sleep 6; echo scan > $LEAK
	if grep -q . $LEAK; then bad=1; echo "#   kmemleak:"; head -12 $LEAK | sed 's/^/#   /'; fi
	how="kmemleak sach"
else how="kernel khong co kmemleak"; fi
result $bad L3 "[HV11] nap/go 20 lan khi ring con du lieu; $how"

for c in $CAPS; do
	echo "## 3. capacity=$c"
	insmod "$KO" capacity="$c" || { result 1 "cap$c" "insmod"; continue; }
	suite "cap$c" -q
	rmmod sbpipe
done

echo "## 4. dmesg toan bo lan chay"
dmesg | sed -n "/$MARK/,\$p" > /tmp/dmesg.run
PAT='BUG:|WARNING:|Oops|kernel BUG|Unable to handle|INFO: task|INFO: rcu|circular locking|inconsistent lock|Call trace:'
grep -E "$PAT" /tmp/dmesg.run | head -5 | sed 's/^/#   /'
grep -q "$MARK" /tmp/dmesg.run && ! grep -Eq "$PAT" /tmp/dmesg.run
result $? K1 "[DD2,DD3] dmesg khong co oops, BUG, WARNING"

echo "# tong: $total test, dat $((total - fails)), khong dat $fails"
[ $fails = 0 ] && { echo "KET QUA: DAT"; exit 0; }
echo "KET QUA: KHONG DAT ($(echo $failed_ids))"; exit 1
