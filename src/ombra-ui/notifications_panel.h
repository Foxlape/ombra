// The Notifications panel, dropped under the bell in the overlay's header: Now (what is hurting
// clips right now) over Earlier (past problems, notice_log.h). Now items are cards with a tone bar
// and their fix as buttons at the bottom right;
// Earlier rows show the title, its time on the right, the detail and an action link, and on hover
// a dismiss x takes the time's place. "Clear" in Earlier's heading drops them all.
//
// The panel draws and reports clicks; the host reads and writes the notices file (off the UI
// thread) and hands it the rows.
#pragma once

#include "ombra-ui/ui/containers.h"
#include "ombra-ui/ui/controls.h"
#include "ombra/json.h"
#include "ombra/notice_log.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ombra_ui {

// What an Earlier row's link does.
enum class NoticeAction { None, ShowLog, OpenFolder };

// What a Now card's buttons do. The host carries it out once the panel has closed.
enum class NowAction { None, ExclusiveHowTo, UseAutoPreset };

struct NowItem {
    std::wstring title, detail;
    ToastCard::Tone tone = ToastCard::Tone::Warning;
    NowAction primary = NowAction::None;    // a filled button at the card's bottom right
    NowAction secondary = NowAction::None;  // text only, left of the primary
};

struct EarlierItem {
    uint64_t        id = 0;
    std::wstring    title, detail, when;
    ToastCard::Tone tone = ToastCard::Tone::Danger;
    NoticeAction    action = NoticeAction::None;
    std::wstring    folder;  // OpenFolder's
};

// Now's items for a get_status reply: a game Ombra can't record in its fullscreen mode first (Home
// shows it too: the game is missing from clips, not just worse), then its `conditions`, worded here
// (the engine sends kinds and numbers, conditions.h). A kind this build doesn't know is left out.
std::vector<NowItem> NowItemsFromStatus(const ombra::JsonValue& status);
std::wstring NowActionLabel(NowAction a);  // empty for None

// The row for `n` as its toast words it, its time as `when` ("14:02", "Yesterday 21:17"). False
// for an event this build doesn't know (an entry from a newer version).
bool EarlierItemFor(const ombra::Notice& n, EarlierItem* out);
// The link's words, empty for None.
std::wstring NoticeActionLabel(NoticeAction a);

class NotificationsPanel : public Popup {
public:
    std::vector<NowItem> now;
    std::vector<EarlierItem> earlier;
    bool earlier_loaded = false;  // the file was read once; before that Earlier shows nothing
    std::function<void(uint64_t id)> on_dismiss;
    std::function<void()> on_clear;
    std::function<void(const EarlierItem&)> on_action;
    std::function<void(NowAction)> on_now_action;

    // Under `anchor` (the bell), right edges aligned, inside `view`. Pixels.
    void Place(const D2D1_RECT_F& anchor, const D2D1_RECT_F& view, const Theme& theme, float s) override;
    // After `now` or `earlier` changed: the new height, the scroll kept in range, no fade.
    void Relayout(const Theme& theme, float s);
    void Draw(ID2D1DeviceContext* dc, const Theme& theme, float s) override;
    CursorKind CursorAt(D2D1_POINT_2F pt) const override;
    bool OnMouseMove(D2D1_POINT_2F pt) override;
    bool OnMouseDown(D2D1_POINT_2F pt) override;
    bool OnKeyDown(UINT vk) override;
    void OnMouseWheel(float delta) override;

    static float WidthDip() { return 320.0f; }

private:
    // Hit parts, in pixels, from Layout.
    struct RowBoxes {
        D2D1_RECT_F row{}, action{}, dismiss{};
    };
    // Wrapped text heights, measured once per Relayout (a text layout per string is too much per frame).
    struct Measured {
        float title = 0, detail = 0;
    };
    void MeasureRows(const Theme& t, float s);
    void Layout(const Theme& t, float s);
    float ContentHeight(const Theme& t, float s) const;  // below the title, unscrolled
    float NowItemHeight(const Theme& t, float s, size_t i) const;
    float EarlierRowHeight(const Theme& t, float s, size_t i) const;
    // Right of an Earlier title: its time, or on hover the x; the wider, so hover never rewraps.
    float TitleReserve(const Theme& t, float s, const EarlierItem& e) const;
    std::vector<Measured> now_m_, earlier_m_;
    int RowAt(D2D1_POINT_2F pt) const;
    enum class Part { None, Action, Dismiss, Clear, NowPrimary, NowSecondary };
    int NowButtonAt(D2D1_POINT_2F pt, Part* part) const;  // the Now card whose button is at `pt`, or -1
    bool InBody(D2D1_POINT_2F pt) const { return PointIn(body_, pt); }

    D2D1_RECT_F anchor_{}, view_{};
    D2D1_RECT_F title_{}, body_{}, clear_{};  // clear_ empty without entries
    std::vector<RowBoxes> rows_;
    // Now's buttons: one ButtonControl per card, kept across relayouts so a status poll doesn't
    // restart its hover fade; the secondary is a text box.
    std::vector<ButtonControl> now_primary_;
    std::vector<D2D1_RECT_F> now_secondary_;
    float content_h_ = 0, scroll_y_ = 0;
    int hovered_row_ = -1, hovered_now_ = -1;
    Part hovered_part_ = Part::None;
    const Theme* theme_ = nullptr;
    float s_ = 1.0f;
};

}  // namespace ombra_ui
