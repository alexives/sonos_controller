// The volume of a group and of one room.
#include <cstdlib>

#include "esphome/components/lvgl/lvgl_esphome.h"
// Where the knob is drawn.
#include <src/widgets/slider/lv_slider_private.h>

#include "speakers.h"

using namespace panel;

namespace {

// Drags the slider on the row of the label `row` from its knob, at `percent`
// of a track from x0 to x1, to `to` percent.
void drag_slider(Point row, int x0, int x1, int percent, int to) {
  t->drag(x0 + (x1 - x0) * percent / 100, row.y, x0 + (x1 - x0) * to / 100, row.y);
}

int volume(const std::string &uuid) { return t->net.get(uuid).volume; }

bool near(int a, int b) { return abs(a - b) <= 2; }

// Both rooms of the group follow, in proportion (20 and 40 at the start), and
// the number on the screen is the one that the speakers have.
void check_group_at_60() {
  CHECK(t->until([] { return near(volume(K), 40) && near(volume(B), 80); }));
  CHECK(t->until([] { return t->shown(std::to_string((volume(K) + volume(B)) / 2)) >= 1; }));
  // One snapshot for each drag keeps the proportion of the rooms.
  CHECK(t->net.get(K).count("SnapshotGroupVolume") == 1 && t->net.get(K).count("SetGroupVolume") >= 1);
  CHECK(t->net.get(K).count("SetVolume") == 0 && t->net.get(B).count("SetVolume") == 0);
  CHECK(volume(D) == 15 && volume(O) == 10);
}

UI_TEST(volume_of_group_on_home) {
  CHECK(home());
  const auto number = t->find("30");
  CHECK(number.size() == 1);
  if (number.size() != 1)
    return;
  drag_slider(number[0], 60, 410, 30, 60);
  check_group_at_60();
}

UI_TEST(volume_of_group_on_groups) {
  CHECK(home() && tap("Groups") && see("Group volume"));
  const auto row = t->find("Group volume");
  CHECK(row.size() == 1);
  if (row.size() != 1)
    return;
  drag_slider(row[0], 163, 388, 30, 60);
  check_group_at_60();
}

UI_TEST(volume_of_one_room) {
  CHECK(home() && tap("Groups") && see("Remove"));
  const auto number = t->find("40");  // Bath
  CHECK(number.size() == 1);
  if (number.size() != 1)
    return;
  drag_slider(number[0], 48, 388, 40, 70);
  CHECK(t->until([] { return near(volume(B), 70); }));
  CHECK(volume(K) == 20 && t->net.get(K).count("SetGroupVolume") == 0);
  // The group volume is the average, and shows it.
  CHECK(see(std::to_string(volume(B))) && see(std::to_string((20 + volume(B)) / 2)));
}

UI_TEST(volume_follows_the_speakers) {
  CHECK(home());
  // As the buttons on the speaker: an event tells the panel.
  t->net.set_volume(K, 50);
  CHECK(see("45") && gone("30"));
}

void find_sliders(lv_obj_t *o, std::vector<lv_obj_t *> &out) {
  if (!lv_obj_is_visible(o))
    return;
  if (lv_obj_check_type(o, &lv_slider_class))
    out.push_back(o);
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    find_sliders(lv_obj_get_child(o, i), out);
}

lv_area_t place(const lv_obj_t *o) {
  lv_area_t a;
  lv_obj_get_coords(o, &a);
  return a;
}

// At each volume from 0 to 100: a row cuts off what is outside of it.
void check_knob(lv_obj_t *slider) {
  const lv_obj_t *row = lv_obj_get_parent(slider);
  const lv_area_t r = place(row);
  const int before = lv_slider_get_value(slider);
  int cut = 0, covers = 0;
  for (int v = 0; v <= 100; v++) {
    lv_slider_set_value(slider, v, LV_ANIM_OFF);
    lv_obj_invalidate(slider);
    lv_refr_now(nullptr);
    const lv_area_t k = reinterpret_cast<lv_slider_t *>(slider)->right_knob_area;
    CHECK(lv_area_get_width(&k) == 28 && lv_area_get_height(&k) == 28);
    cut += k.x1 < r.x1 || k.x2 > r.x2 || k.y1 < r.y1 || k.y2 > r.y2;
    for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
      const lv_obj_t *o = lv_obj_get_child(row, i);
      const lv_area_t a = place(o);
      covers += o != slider && k.x1 <= a.x2 && k.x2 >= a.x1 && k.y1 <= a.y2 && k.y2 >= a.y1;
    }
  }
  lv_slider_set_value(slider, before, LV_ANIM_OFF);
  CHECK(cut == 0);
  CHECK(covers == 0);
}

// The slider takes the touch in all of its row's height, from `x0` to `x1`.
void check_touch(lv_obj_t *slider, int x0, int x1) {
  const lv_area_t r = place(lv_obj_get_parent(slider));
  for (int x : {x0, (x0 + x1) / 2, x1})
    for (int y : {r.y1, (r.y1 + r.y2) / 2, r.y2}) {
      lv_point_t p{x, y};
      CHECK(lv_indev_search_obj(lv_screen_active(), &p) == slider);
    }
}

UI_TEST(volume_knob_is_whole) {
  CHECK(home() && tap("Groups") && see("Remove"));
  t->net.set_volume(K, 0);
  t->net.set_volume(B, 1);
  CHECK(t->until([] { return t->find("0").size() == 2 && t->find("1").size() == 1; }));
  t->picture("volume_low");
  t->on_main([] {
    lv_obj_update_layout(lv_screen_active());
    std::vector<lv_obj_t *> sliders;
    find_sliders(lv_screen_active(), sliders);
    // The group, Kitchen and Bath. Den's row can be on the screen too.
    CHECK(sliders.size() >= 3);
    for (size_t i = 0; i < sliders.size() && i < 3; i++) {
      check_knob(sliders[i]);
      lv_obj_t *row = lv_obj_get_parent(sliders[i]);
      const lv_area_t r = place(row);
      // From just beside the word, or from the edge of the card, to the number.
      const int from = i == 0 ? place(lv_obj_get_child(row, 0)).x2 - 3 : r.x1;
      check_touch(sliders[i], from, r.x2 - (i == 0 ? 28 : 34));
    }
  });
}

}  // namespace
