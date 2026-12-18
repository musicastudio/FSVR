# The main window's layout at 1x, in window pixels (x right, y down): what build_chrome.py cuts into the chrome
# and where plugin/skin/views/main.json puts its embeds and tabs. Move something here, render the chrome again
# and move the widget to match.
W, H = 1514, 952

DEPTH = 6            # every well is cut this deep, with 45 degree walls as wide as it is deep
RADIUS = 10          # the wells' corner radius at the surface

TOPBAR = (0, 0, W, 134)          # the top bar's widgets sit straight on the chrome
OLD_W = 1422                     # the old window's width: the top bar's right-hand group moves by W - OLD_W

# the page tabs across the top of the content well, each a raised plate with square ends until chosen, when it
# is cut into the chrome with the well and opens into it; the first starts at the well's left edge, so sunk, its
# wall runs straight down into the well's (whose corner there is square). The art is named by slot
# (buttons/tab_1 to tab_8), since each tile is cut from the chrome where the tab stands and carries that spot's
# shading, so reordering this list moves the captions and pages over art that stays put.
TAB_Y, TAB_H, TAB_W, TAB_SLANT, TAB_GAP, TAB_X = 138, 34, 150, 0, 4, 8
TABS = [   # name, caption, the page it shows
    ('browser', 'Browser', 'page_library'),
    ('performance', 'Performance', 'page_parts'),   # the performance's own settings and its four parts
    ('part', 'Part 1', 'page_quick'),               # the part the pages edit, named by its number
    ('voice', 'Voice', 'page_operator'),            # and the six other expert pages, its sub-tabs
    ('fseq', 'Fseq', 'page_fseq'),
    ('effects', 'Effects', 'page_fx'),
    ('system', 'System', 'page_master'),
    ('options', 'Options', 'page_options'),
]
CONTENT = (8, TAB_Y + TAB_H, 1235, 566)          # the pages embed, and the well around it
SUBTABS = 30                                      # the Voice tab's sub-tabs over its pages
OPCOL = (1251, TAB_Y, W - 8 - 1251, CONTENT[1] + CONTENT[3] - TAB_Y)   # the operator panel and the expert pages
KEYWELL = (8, CONTENT[1] + CONTENT[3] + 6, W - 16, H - 4 - (CONTENT[1] + CONTENT[3] + 6))
WHEEL_Y, WHEEL_H = KEYWELL[1] + DEPTH + 2, 26     # the pitch and mod wheels, lying across the strip over the keys
KEYS_Y, KEYS_H = WHEEL_Y + WHEEL_H + 3, 161       # the keyboard: 88 keys, A0 to C8
# The compact keyboard, the default (Options, Keys): no strip over the keys, the wheels stand at their left, so
# its well is shorter by the strip and the window with it (keys.json; keys_top.json is the one above)
KEYWELL_COMPACT = (KEYWELL[0], KEYWELL[1], KEYWELL[2], 2 * DEPTH + 2 + KEYS_H)
H_COMPACT = KEYWELL_COMPACT[1] + KEYWELL_COMPACT[3] + 4


def tab_rect(i):
    return (TAB_X + i * (TAB_W + TAB_GAP), TAB_Y, TAB_W, TAB_H)


assert KEYS_Y + KEYS_H <= KEYWELL[1] + KEYWELL[3], 'the keys run past their well'
