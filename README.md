# mismatch

If you test a trading strategy on old data, your own orders are missing from
that data. The simplest backtests ignore this. They let you buy the same
shares twice, because the shares you bought a second ago are still sitting in
the recorded order book.

Mismatch measures how big that mistake is. It replays a real NASDAQ trading
day, adds orders that were never sent, and matches everything that follows by
the exchange's own rules. Then it compares the new day with the real one.

## What it found

I bought or sold shares in 10 equal pieces, starting every five minutes
through 30 December 2019. The careful backtest reads the full order book
before each piece but forgets the pieces it already sent. The table shows how
much of the replayed cost it missed for 5,000 shares.

| | 1 second apart | 10 seconds apart | 60 seconds apart |
|---|---|---|---|
| QQQ | 8% | 1% | 0% |
| AAPL | 36% | 2% | 0% |
| MSFT | 42% | 4% | 0% |
| INTC | 47% | 8% | 0% |
| AMZN | 66% | 34% | 6% |

So forgetting your own orders is harmless if you trade slowly in a busy stock,
and a serious error if you trade quickly. AMZN traded near $1,850 with few
shares on display, and there the error was still visible a minute later.

In basis points, those 5,000 AAPL shares sent one second apart cost 0.46 at the
best displayed price, 0.83 to the careful backtest, and 1.29 in the replay.

Two more results:

- **The price recovers long before the book does.** After buying or selling
  1,000 shares of AAPL at once, the best price was wrong for less than a second
  in total (median). It took about 11 seconds for the whole book to become
  identical to the real one again.
- **In-and-out trades showed no error of this kind.** I also tried a simple
  strategy that trades on order book imbalance and gets out 10 seconds later.
  Its replayed profit equalled the careful backtest's, because buying uses up
  sell orders and getting out uses up buy orders. What mattered there was
  reading the book at all. At the mid price the strategy made money in AAPL.
  At prices it could really have traded at, it lost money at every size.

### Orders that wait in line

A cheaper way to trade is to post an order at the best price and wait. A common
backtest shortcut says you traded as soon as the market reached your price. In
reality everyone who was there first trades before you.

I posted 100 shares at the best bid or ask every minute and cancelled 10 seconds
later. Gain is in cents per share, against the mid price 10 seconds after the
fill.

| | shortcut says filled | really got any shares | shortcut's gain | real gain |
|---|---|---|---|---|
| AAPL | 68% | 65% | -1.4 | -1.8 |
| AMZN | 29% | 22% | -11.5 | -21.3 |
| INTC | 35% | 29% | -0.3 | -0.4 |
| MSFT | 63% | 57% | -0.2 | -0.4 |
| QQQ | 63% | 62% | -0.4 | -0.5 |

The shortcut adds only a few fills, but they are the good ones. In all five
symbols, the orders it wrongly counts would have made money on average, because
the price touched them and turned back. The orders that really filled lost money
on average, because the price kept going.

Full output is in [results/2019-12-30.txt](results/2019-12-30.txt).

## What it does not tell you

Nobody in the replay reacts. Real traders would see your order. Some would
offer more shares, which makes the real cost lower, and some would move their
prices away, which makes it higher. This measures only the mechanical part.

It also covers one quiet day between Christmas and New Year, five symbols, and
only displayed orders on NASDAQ. Hidden orders and other exchanges are left
out, so a real order would have found more shares than this one did. The
confidence intervals in the output treat each start time as independent, which
is generous.

An order of ours can also leave behind orders that really traded. Nobody ever
cancelled those, so they stay on the replayed book until someone trades with
them.

Two things about the traders are not in the data, so they are assumptions you
can switch:

| Question | Default | Option |
|---|---|---|
| How far would an incoming order chase the price? | No worse than it really paid | `--chase`: as far as needed |
| If your order used up someone's shares, does their next replace still go in? | No, the exchange rejects it | `--requote`: yes |

For AAPL, no combination changed the 5,000-share, one-second cost by more than
about 3%.

## Is the replay right?

Run with no added orders, it reproduces the real day exactly. Across AAPL,
AMZN, INTC, MSFT and QQQ, all 150,003 executions come out with the same resting
orders, sizes and prices NASDAQ reported. After every event, the best bid and
ask match a second book built from the reported trades with no matching logic.

My earlier project [matchbook](https://github.com/Arman-Chaudhury/matchbook)
got 147,701 of those and explained the other 2,302: NASDAQ ranks orders by when
it received them, not by when the feed published them. This book ranks them
that way, so there is nothing left to explain.

Orders that wait in line get a separate check. How much a waiting order should
fill can be worked out from the feed alone: it gets every share that really went
to someone behind it. In 900 random cases the replay and that sum agree exactly
when `--requote` is on. By default they differ in 1 of the 900, for a reason the
test explains.

## How it works

1. **The tape.** The feed says which resting orders were hit, never which order
   hit them. Consecutive executions at the same nanosecond are folded back into
   one incoming order, so it can be sent again into a different book.
2. **The book.** Flat arrays linked by index instead of pointers. Copying a book
   copies a few blocks of memory.
3. **Knowing when to stop.** Each book keeps a running hash of its orders. When
   the hash equals the real day's hash at the same moment, the two books are
   the same, and so is everything that follows. The replay stops there. A test
   checks that carrying on to the close gives the same answer.
4. **Many worlds from one pass.** One book walks through the day, and each
   experiment branches off from it.

### fork() or copy?

I expected `fork()` to win. It gives a child process its own view of all memory
without copying it up front. It did beat replaying from the start of the day,
but copying the book beat both.

```
AAPL, 100 worlds of 500 shares, 8 workers
method    workers  best of 3      per world vs scratch
scratch         1    18.83 s     188.311 ms       1.0x
copy            1     0.27 s       2.661 ms      70.8x
fork            1     0.43 s       4.276 ms      44.0x
scratch         8     3.67 s      36.687 ms       1.0x
copy            8     0.21 s       2.143 ms      17.1x
fork            8     0.59 s       5.851 ms       6.3x
```

That is on an Apple M1 running macOS. To see why, I ran it on Linux and split the
cost of one world into parts. `strace` showed nearly all system call time in
`clone` and `wait4`. `perf` showed the kernel busy in `copy_present_ptes` and
`copy_pte_range`. Those copy the page table, which is the kernel's list of where
each 4 KB of memory lives. The child only reads the day's data, but `fork()` was
copying the page table entries for all of it.

Linux can skip those entries for shared mappings and look the pages up later. So
I put the day's data in shared memory (`--shared`), which changed the cost a lot:

| microseconds per world | data | copy the book | fork | fork with `--shared` |
|---|---|---|---|---|
| AMZN | 52 MB | 2,561 | 5,559 | 3,633 |
| AAPL | 172 MB | 729 | 6,949 | 1,289 |
| QQQ | 305 MB | 303 | 9,613 | 669 |

With ordinary memory, the `fork()` call itself got slower as the data grew, from
1.2 ms to 4.5 ms. With shared memory it stayed under 0.3 ms.

Copying still wins. The book is small and flat, 0.5 to 2.7 MB, so copying it
takes less time than starting and ending a process. The child also takes page
faults as it changes its own copy of the book, so its replay is slower too.

These are from one GitHub Actions machine, a virtual one with 4 CPUs. Another run
landed on a different CPU and had different times, so trust the pattern more than
the digits. The full output is in
[results/linux-2019-12-30.txt](results/linux-2019-12-30.txt), and
[scripts/linux-study.sh](scripts/linux-study.sh) reruns it. All three methods are
kept, and the tests require them to give identical answers.

## Running it

It needs a C++20 compiler and zlib. There are no other dependencies.

```
make
make test
```

To try it without NASDAQ's data, make a random trading day:

```
./build/mismatch synth build/day.itch.gz 200000 1
./build/mismatch verify build/day.itch.gz TEST
./build/mismatch probe build/day.itch.gz TEST
```

For the real day, use matchbook's extractor, which streams the file from NASDAQ
and keeps five symbols. The data is not included here because NASDAQ's terms do
not clearly allow sharing it. Then this regenerates every number above:

```
scripts/reproduce.sh itch-20191230.itch.gz
```

`make san` and `make tsan` run the tests under the address, undefined behavior
and thread sanitizers.

## Related work

The effect itself is known. [Coletta et al.](https://arxiv.org/abs/2306.12806)
describe a large order moving the price mechanically in a market replay, and the
price coming back once later orders arrive. I did not
find a public measurement of how much it distorts a backtest, order by order, on
a replay checked against NASDAQ's own executions. That is what this adds.

## License

MIT
