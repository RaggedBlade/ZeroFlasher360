/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_menu.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool visited[ZfMenuCount];
static unsigned actions[ZfActionCount];
static void visit(ZfMenuId id) {
    assert(id < ZfMenuCount && !visited[id]);
    visited[id] = true;
    ZfMenuState state = {.page = id};
    const ZfMenuPage* page = zf_menu_page(&state);
    assert(page->count && page->title && strlen(page->title) <= 16);
    zf_menu_move(&state, true);
    assert(state.selected == page->count - 1);
    zf_menu_move(&state, false);
    assert(state.selected == 0);
    for(unsigned row = 0; row < page->count; ++row) {
        state.selected = row;
        const ZfMenuItem* item = zf_menu_current(&state);
        assert(item->label && strlen(item->label) <= 23);
        assert(item->hint && *item->hint && strlen(item->hint) <= 24);
        unsigned first = zf_menu_first_visible(&state);
        assert(first <= row && row < first + ZfMenuRows && first < page->count);
        ZfMenuState selected = state;
        ZfMenuAction action = zf_menu_choose(&selected);
        if(item->action == ZfActionNone) {
            assert(action == ZfActionNone && selected.page == item->submenu && selected.selected == 0);
            ZfMenuState back = selected;
            assert(zf_menu_back(&back) && back.page == id && back.selected == row);
            visit(selected.page);
        } else {
            assert(action == item->action && action >= 0 && action < ZfActionCount);
            assert(selected.page == state.page && selected.selected == state.selected);
            ++actions[action];
        }
    }
}
int main(void) {
    ZfMenuState state = {0};
    assert(zf_menu_page(&state)->count == 5);
    assert(!zf_menu_back(&state));
    assert(zf_menu_choose(&state) == ZfActionNone && state.page == ZfMenuRead);
    assert(zf_menu_choose(&state) == ZfActionBackup);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionJrunnerRead);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionSdExport);
    assert(zf_menu_back(&state) && state.page == ZfMenuHome && state.selected == 0);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionNone && state.page == ZfMenuWrite);
    assert(zf_menu_page(&state)->count == 3);
    assert(!strcmp(zf_menu_current(&state)->label, "SD to console"));
    assert(zf_menu_choose(&state) == ZfActionSdWrite);
    zf_menu_move(&state, false);
    assert(!strcmp(zf_menu_current(&state)->label, "J-Runner to console"));
    assert(zf_menu_choose(&state) == ZfActionJrunnerWrite);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionCapture);
    assert(zf_menu_back(&state) && state.page == ZfMenuHome && state.selected == 1);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionNone && state.page == ZfMenuVerify);
    assert(zf_menu_choose(&state) == ZfActionVerify);
    assert(zf_menu_back(&state) && state.selected == 2);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionNone && state.page == ZfMenuInfo);
    assert(zf_menu_choose(&state) == ZfActionDetect);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionLibrary);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionOpen);
    assert(zf_menu_back(&state) && state.page == ZfMenuHome && state.selected == 3);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionNone && state.page == ZfMenuTools);
    assert(zf_menu_page(&state)->count == 6);
    assert(zf_menu_choose(&state) == ZfActionNone && state.page == ZfMenuConnection);
    assert(!strcmp(zf_menu_current(&state)->label, "SPI1 - recommended"));
    assert(zf_menu_choose(&state) == ZfActionSpi);
    zf_menu_move(&state, false);
    assert(!strcmp(zf_menu_current(&state)->label, "GPIO"));
    assert(zf_menu_choose(&state) == ZfActionGpio);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionRetest);
    assert(zf_menu_back(&state) && state.page == ZfMenuTools && state.selected == 0);
    zf_menu_move(&state, true);
    assert(zf_menu_choose(&state) == ZfActionAbout);
    state.selected = 1;
    assert(zf_menu_choose(&state) == ZfActionNone && state.page == ZfMenuRecovery);
    assert(zf_menu_choose(&state) == ZfActionReview);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionPcReview);
    zf_menu_move(&state, false);
    assert(zf_menu_choose(&state) == ZfActionUsbRecover);
    assert(zf_menu_back(&state) && state.page == ZfMenuTools && state.selected == 1);
    visit(ZfMenuHome);
    for(unsigned page = 0; page < ZfMenuCount; ++page) assert(visited[page]);
    for(unsigned action = 0; action < ZfActionCount; ++action) assert(actions[action] == 1);
    puts("Menus: all paths reachable once, read/write separation, recovery, About, Back and scrolling passed");
    return 0;
}
