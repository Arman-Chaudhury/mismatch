#!/bin/sh
# Where does the time go when each world is a forked process on Linux?
# Usage: scripts/linux-study.sh FEED SYMBOL...   Needs perf and strace.
set -eu
feed=$1
shift
make -s
bin=./build/mismatch
echo "$(uname -sr), $(nproc) CPUs, $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2)"
echo "transparent huge pages: $(cat /sys/kernel/mm/transparent_hugepage/enabled)"
$bin verify "$feed" "$@"
for s in "$@"; do
    echo
    $bin anatomy "$feed" "$s"
    $bin anatomy "$feed" "$s" --shared
done
echo
$bin bench "$feed" "$1" --worlds 200
echo "The same with --shared:"
$bin bench "$feed" "$1" --worlds 200 --shared

# One world per process, one at a time, so the kernel work is easy to see.
run="$bin probe $feed $1 --every 20 --sizes 500 --method fork --workers 1"
for shared in "" --shared; do
    echo
    echo "== strace: system calls with fork $shared"
    strace -f -c -o build/strace.txt $run $shared > /dev/null
    head -9 build/strace.txt
    echo
    echo "== perf: where the kernel spends time with fork $shared"
    sudo perf record -q -e cpu-clock -F 5000 -o build/perf.data -- $run $shared > /dev/null 2>&1
    sudo perf report -i build/perf.data --sort dso,symbol --stdio 2>/dev/null |
        sed -n 's/ *$//; /^ *[0-9]/p' | sed -n 1,15p
done
