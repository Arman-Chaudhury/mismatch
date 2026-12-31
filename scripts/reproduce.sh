#!/bin/sh
# Regenerates every number in the README. Usage: scripts/reproduce.sh FEED
set -eu
feed=$1
make -s
mkdir -p results/raw
{
    ./build/butterfly verify "$feed" AAPL AMZN INTC MSFT QQQ
    for s in AAPL AMZN INTC MSFT QQQ; do
        echo
        ./build/butterfly probe "$feed" $s --every 120 --csv results/raw/probe-$s.csv
        echo
        ./build/butterfly slices "$feed" $s --csv results/raw/slices-$s.csv
        echo
        ./build/butterfly imbalance "$feed" $s --every 60 --csv results/raw/imbalance-$s.csv
    done
    for rules in --requote --chase "--chase --requote"; do
        echo
        ./build/butterfly slices "$feed" AAPL $rules --gaps 1,10,60
    done
} > results/2019-12-30.txt
./build/butterfly bench "$feed" AAPL --worlds 100 > results/bench.txt
