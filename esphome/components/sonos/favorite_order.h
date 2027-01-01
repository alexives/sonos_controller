// The order that the user gave the favorites of one device. It knows only
// keys (a hash of the address), so anything with an address can have a place.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace sonos_core {

class FavoriteOrder {
 public:
  // Enough for three households of 70 favorites. In a longer list the first
  // ones have a place, and the rest follow as in Sonos.
  static constexpr size_t MAX = 256;

  struct Place {
    uint32_t key;
    // For how many changes of the order in a row the speakers did not have it.
    uint8_t missed;
  };

  // Empty: no order of its own, all is as in Sonos.
  bool empty() const { return this->places_.empty(); }
  const std::vector<Place> &places() const { return this->places_; }
  // What was saved: the first MAX, and each key once.
  void load(const std::vector<Place> &saved);
  // `wanted`: each key once. `known`: what the speakers have now. A key that
  // has a place and is not in `wanted` stays behind the one that it follows
  // now, but a known one goes when `wanted` is full. Above MAX, the unknown ones that were away longest go first. False
  // when the order was the same before.
  bool set(const std::vector<uint32_t> &wanted, const std::vector<uint32_t> &known);
  void clear() { std::vector<Place>().swap(this->places_); }

  // Sorts `list`, of which `key(item)` gives the key. What has no place goes
  // to the end and keeps its order there. Takes 2 bytes of RAM for each item.
  template<class T, class Key> void sort(std::vector<T> &list, const Key &key) const {
    if (this->empty())
      return;
    std::vector<uint16_t> at;
    at.reserve(list.size());
    for (const T &item : list)
      at.push_back(this->place_of_(key(item)));
    // By hand, because std::stable_sort takes RAM for a copy of the list.
    for (size_t i = 1; i < list.size(); i++) {
      const uint16_t place = at[i];
      if (place >= at[i - 1])
        continue;
      T item = std::move(list[i]);
      size_t to = i;
      for (; to > 0 && at[to - 1] > place; to--) {
        at[to] = at[to - 1];
        list[to] = std::move(list[to - 1]);
      }
      at[to] = place;
      list[to] = std::move(item);
    }
  }

 private:
  // MAX when it has none.
  uint16_t place_of_(uint32_t key) const;

  std::vector<Place> places_;
};

}  // namespace sonos_core
