// The Dial's label for a group, and names that are long or have emoji.
#include <cstring>

#include "speakers.h"

#include "esphome/components/sonos/controller.h"

using namespace dial;

namespace {

// The label above the art: the only one with this end.
std::string label_with(const std::string &end) {
  std::string out;
  t->on_main([&] {
    for (lv_obj_t *o : widgets(&lv_label_class)) {
      const std::string s = lv_label_get_text(o);
      if (s.size() > end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0)
        out = s;
    }
  });
  return out;
}

// The kitchen gets this name; the label then starts with `start` and ends in "… + 1".
std::string renamed(const std::string &name, const std::string &start) {
  t->net.rename(K, name);
  const std::string end = "\u2026 + 1";
  t->until([&] { return label_with(end).compare(0, start.size(), start) == 0; });
  return label_with(end);
}

// Every byte belongs to a whole character.
bool whole(const std::string &s) {
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = s[i];
    const size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (len == 0 || i + len > s.size())
      return false;
    for (size_t j = 1; j < len; j++)
      if ((s[i + j] & 0xC0) != 0x80)
        return false;
    i += len;
  }
  return true;
}

UI_TEST(long_room_name) {
  CHECK(home());
  // Cut before the number, which always shows.
  const std::string cut = renamed("Upstairs Reading Room", "Upstairs");
  CHECK(!cut.empty() && cut.size() < strlen("Upstairs Reading Room + 1") && whole(cut));
  // The same without a number: "only", when the ring is for the group.
  change([](auto &v) { v.ring_group = true; });
  t->tap(120, 30);
  CHECK(t->until([] { return label_with(" only").find("Upstairs") == 0; }));
  CHECK(label_with(" only").find("\u2026") != std::string::npos);
}

UI_TEST(long_name_with_other_letters) {
  CHECK(home());
  // Two, three and four bytes for each letter: a cut never splits one.
  const std::string two = renamed("\u00C9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9\u00E9",
                                  "\u00C9");
  CHECK(!two.empty() && whole(two));
  const std::string three = renamed("\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2\u5BA2", "\u5BA2");
  CHECK(!three.empty() && whole(three));
}

// The cut drops one letter at a time, also next to a letter of two bytes.
UI_TEST(long_name_keeps_what_fits) {
  CHECK(home());
  const std::string with = renamed("Ren\u00E9 Ren\u00E9 Ren\u00E9 Ren\u00E9", "Ren");
  const std::string plain = renamed("Rene Rene Rene Rene", "Rene");
  CHECK(!with.empty() && !plain.empty() && whole(with));
  // Both are cut after the same number of letters.
  auto letters = [](const std::string &s) {
    size_t n = 0;
    for (const char c : s)
      n += (c & 0xC0) != 0x80;
    return n;
  };
  CHECK(letters(with) == letters(plain));
}

UI_TEST(name_with_emoji) {
  CHECK(home());
  t->net.rename(K, "Kitchen \U0001F373");
  t->net.rename(B, "Bath \U0001F6C1");
  CHECK(t->quiet());
  CHECK(see("Kitchen + 1"));
  t->net.rename(K, "Den \U0001F373");
  CHECK(see("Den + 1"));
}

UI_TEST(group_changes) {
  CHECK(home());
  t->tap(120, 30);
  CHECK(see("All 2 rooms"));
  t->net.leave(B);
  // One room: no label, and the ring is for the room.
  CHECK(gone("All 2 rooms"));
  CHECK(t->shown_part("Kitchen") == 0);
  CHECK(ring(20, YELLOW));
  // The label's place does nothing now.
  t->tap(120, 30);
  settle();
  CHECK(t->shown_part("rooms") == 0);
  t->turn(1);
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  CHECK(t->net.get(K).count("SetGroupVolume") == 0);
}

UI_TEST(group_changes_in_favorites) {
  CHECK(home());
  swipe_up();
  CHECK(see("Favorites"));
  t->net.leave(B);
  CHECK(t->quiet());
  CHECK(t->shown("Favorites") == 1);
  swipe_down();
  CHECK(see("First"));
  CHECK(t->shown_part("Kitchen") == 0);
}

UI_TEST(hidden_room) {
  CHECK(home());
  t->on_main([] { t->sonos()->controller().set_hidden_rooms({B}); });
  CHECK(gone("Kitchen + 1"));
  CHECK(t->shown("First") == 1 && ring(20, YELLOW));
  t->on_main([] { t->sonos()->controller().set_hidden_rooms({}); });
  CHECK(see("Kitchen + 1"));
}

}  // namespace
