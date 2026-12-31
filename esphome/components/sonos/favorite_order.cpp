#include "favorite_order.h"

namespace sonos_core {

uint16_t FavoriteOrder::place_of_(uint32_t key) const {
  size_t i = 0;
  while (i < this->places_.size() && this->places_[i].key != key)
    i++;
  return i < this->places_.size() ? i : MAX;
}

void FavoriteOrder::load(const std::vector<Place> &saved) {
  this->clear();
  this->places_.reserve(std::min(saved.size(), MAX));
  for (const Place &p : saved)
    if (this->places_.size() < MAX && this->place_of_(p.key) == MAX)
      this->places_.push_back(p);
}

bool FavoriteOrder::set(const std::vector<uint32_t> &wanted, const std::vector<uint32_t> &known) {
  std::vector<Place> next;
  next.reserve(wanted.size() + this->places_.size());
  for (uint32_t key : wanted)
    next.push_back({key, 0});
  size_t at = 0;  // behind the key that came before in the old order
  for (const Place &p : this->places_) {
    auto same = std::find_if(next.begin(), next.end(), [&p](const Place &n) { return n.key == p.key; });
    if (same == next.end()) {
      // A full list has no room to name one that the user moved out of it.
      if (wanted.size() >= MAX && std::find(known.begin(), known.end(), p.key) != known.end())
        continue;
      same = next.insert(next.begin() + at, p);
    }
    same->missed = p.missed;
    at = same - next.begin() + 1;
  }
  for (Place &p : next) {
    if (std::find(known.begin(), known.end(), p.key) != known.end())
      p.missed = 0;
    else if (p.missed < UINT8_MAX)
      p.missed++;
  }
  while (next.size() > MAX) {
    // Of those that were away as long, the last one. With all known, too.
    auto out = next.end() - 1;
    for (auto p = next.end() - 1; p != next.begin();)
      if ((--p)->missed > out->missed)
        out = p;
    next.erase(out);
  }
  const bool same = std::equal(next.begin(), next.end(), this->places_.begin(), this->places_.end(),
                               [](const Place &a, const Place &b) { return a.key == b.key; });
  if (same)
    return false;
  this->places_ = std::move(next);
  this->places_.shrink_to_fit();
  return true;
}

}  // namespace sonos_core
