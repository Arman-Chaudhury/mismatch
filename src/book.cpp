#include "book.hpp"

#include <algorithm>

namespace bf {
namespace {

uint64_t mix(uint64_t ref, int32_t left) {  // splitmix64 finalizer
    uint64_t x = ref * 0x9E3779B97F4A7C15ull + uint64_t(left) * 0xD6E8FEB86659FD93ull;
    x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ x >> 27) * 0x94D049BB133111EBull;
    return x ^ x >> 31;
}

}  // namespace

void RefMap::grow() {
    std::vector<uint64_t> k(keys_.size() * 2);
    std::vector<int32_t> v(k.size());
    k.swap(keys_);
    v.swap(vals_);
    for (size_t i = 0; i < k.size(); i++)
        if (k[i]) put(k[i], v[i]);
}

void RefMap::erase(uint64_t k) {
    size_t i = home(k);
    while (keys_[i] != k) {
        if (keys_[i] == 0) return;
        i = (i + 1) & mask();
    }
    n_--;
    for (size_t j = (i + 1) & mask(); keys_[j]; j = (j + 1) & mask()) {
        // Move j back into the hole unless its home lies after the hole.
        if (((j - home(keys_[j])) & mask()) >= ((j - i) & mask())) {
            keys_[i] = keys_[j];
            vals_[i] = vals_[j];
            i = j;
        }
    }
    keys_[i] = 0;
}

Book::Levels::iterator Book::locate(Side s, uint32_t price) {
    Levels& ls = levels(s);
    return std::lower_bound(ls.begin(), ls.end(), price, [s](const Level& l, uint32_t p) {
        return s == Side::Buy ? l.price < p : l.price > p;
    });
}

void Book::rest(uint64_t ref, Side side, uint32_t price, int32_t qty) {
    int32_t i;
    if (free_.empty()) {
        i = int32_t(nodes_.size());
        nodes_.emplace_back();
    } else {
        i = free_.back();
        free_.pop_back();
    }
    auto l = locate(side, price);
    if (l == levels(side).end() || l->price != price) l = levels(side).insert(l, {price, -1, -1, 0});

    // Usually the newest reference, so walk from the back.
    int32_t after = l->tail;
    while (after >= 0 && nodes_[after].ref > ref) after = nodes_[after].prev;
    int32_t before = after >= 0 ? nodes_[after].next : l->head;
    nodes_[i] = {ref, price, qty, after, before, side};
    (after >= 0 ? nodes_[after].next : l->head) = i;
    (before >= 0 ? nodes_[before].prev : l->tail) = i;
    l->qty += qty;
    refs_.insert(ref, i);
    hash_ += mix(ref, qty);
}

void Book::unlink(int32_t i, Level& l) {
    Node& n = nodes_[i];
    (n.prev >= 0 ? nodes_[n.prev].next : l.head) = n.next;
    (n.next >= 0 ? nodes_[n.next].prev : l.tail) = n.prev;
    refs_.erase(n.ref);
    free_.push_back(i);
}

Cost Book::take(Side taker, uint32_t limit, int64_t qty, std::vector<Fill>* out) {
    Cost c;
    Levels& ls = levels(opposite(taker));
    while (c.qty < qty && !ls.empty() && crosses(taker, limit, ls.back().price)) {
        Level& l = ls.back();
        Node& n = nodes_[l.head];
        const int32_t q = int32_t(std::min<int64_t>(n.left, qty - c.qty));
        if (out) out->push_back({n.ref, l.price, q});
        c.qty += q;
        c.notional += int64_t(l.price) * q;
        l.qty -= q;
        hash_ -= mix(n.ref, n.left);
        if ((n.left -= q) > 0) {
            hash_ += mix(n.ref, n.left);
            break;
        }
        unlink(l.head, l);
        if (l.head < 0) ls.pop_back();
    }
    return c;
}

Cost Book::price_of(Side taker, uint32_t limit, int64_t qty) const {
    Cost c;
    const Levels& ls = levels(opposite(taker));
    for (auto l = ls.rbegin(); l != ls.rend() && c.qty < qty && crosses(taker, limit, l->price); ++l) {
        const int64_t q = std::min(l->qty, qty - c.qty);
        c.qty += q;
        c.notional += int64_t(l->price) * q;
    }
    return c;
}

int32_t Book::left(uint64_t ref) const {
    const int32_t i = refs_.find(ref);
    return i < 0 ? 0 : nodes_[i].left;
}

int32_t Book::reduce(uint64_t ref, int32_t qty) {
    const int32_t i = refs_.find(ref);
    if (i < 0) return 0;
    Node& n = nodes_[i];
    qty = std::min(qty, n.left);
    auto l = locate(n.side, n.price);
    l->qty -= qty;
    hash_ -= mix(n.ref, n.left);
    if ((n.left -= qty) > 0) {
        hash_ += mix(n.ref, n.left);
    } else {
        const Side s = n.side;
        unlink(i, *l);
        if (l->head < 0) levels(s).erase(l);
    }
    return qty;
}

Quote Book::best(Side side) const {
    const Levels& ls = levels(side);
    return ls.empty() ? Quote{} : Quote{ls.back().price, ls.back().qty};
}

std::vector<Fill> Book::dump(Side side) const {
    std::vector<Fill> v;
    const Levels& ls = levels(side);
    for (auto l = ls.rbegin(); l != ls.rend(); ++l)
        for (int32_t i = l->head; i >= 0; i = nodes_[i].next) v.push_back({nodes_[i].ref, l->price, nodes_[i].left});
    return v;
}

}  // namespace bf
