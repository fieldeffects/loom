#|
 | editor/init.scm — default editor layout (entry point).
 |
 | The host (editor/editor.h) evaluates, in order: common.scm (helpers),
 | tuning.scm (engine tuning table), one .scm per node type (viewport.scm,
 | toolbar.scm, …), then this file. Each node type is instantiated with
 | (load-module "<prefix>") and placed with (place-node …) — one pair of
 | calls per node, like old loom's patches/init.scm.
 |
 | The C host reads back the published variables editor-viewport-node,
 | editor-viewport-uid and the control uids below to grab its handles.
 | See docs/gui.md.
 |#

(define editor-viewport-node (load-module "viewport"))
(place-node editor-viewport-node 0 0)

;; The sidebar strip: glued to the left window border, full window height
;; (sidebar-anchors = LEFT|TOP|BOTTOM). Placed at (0,0).
(define editor-sidebar-node (load-module "sidebar"))
(place-node editor-sidebar-node 0 0)

;; Panels are docked with the shared layout margin (common.scm), right of the
;; sidebar strip: the stats panel at the top-left, the toolbar below it;
;; the terragen panel hugs the right edge (clamped so it stays on screen).
(define editor-stats-node (load-module "stats"))
(place-node editor-stats-node (+ sidebar-width ui-margin) ui-margin)

(define editor-toolbar-node (load-module "toolbar"))
(place-node editor-toolbar-node (+ sidebar-width ui-margin)
            (+ ui-margin stats-height ui-gap))

(define editor-terragen-node (load-module "terragen"))
(place-node editor-terragen-node
            (max ui-margin (- *editor-width* terragen-width ui-margin))
            ui-margin)

;; The lights panel hugs the bottom-right corner (clamped so it stays on screen).
(define editor-lights-node (load-module "lights"))
(place-node editor-lights-node
            (max ui-margin (- *editor-width* lights-width ui-margin))
            (max ui-margin (- *editor-height* lights-height ui-margin)))

;; Handles published for the C host (read back via s7_name_to_value).
(define editor-viewport-uid viewport-uid)
(define editor-sidebar-tb-uid sb-tb-uid)
(define editor-sidebar-stats-uid sb-stats-uid)
(define editor-fps-uid      st-fps-uid)
(define editor-add-uid      tb-add-uid)
(define editor-sub-uid      tb-sub-uid)
(define editor-snets-uid    tb-snets-uid)
(define editor-dcon-uid     tb-dcon-uid)
(define editor-texture-uid  tb-texture-uid)
(define editor-brush-uid     tb-brush-uid)
(define editor-view-uid      tb-view-uid)
(define editor-mode-uid      tb-mode-uid)
(define editor-norm-uid      tb-norm-uid)
(define editor-save-uid      tb-save-uid)
(define editor-load-uid      tb-load-uid)
(define editor-stats-uid     st-stats-uid)
(define editor-tg-sizex-uid  tg-sizex-uid)
(define editor-tg-sizey-uid  tg-sizey-uid)
(define editor-tg-maxh-uid   tg-maxh-uid)
(define editor-tg-feature-uid tg-feature-uid)
(define editor-tg-seed-uid   tg-seed-uid)
(define editor-tg-rocks-uid  tg-rocks-uid)
(define editor-tg-gen-uid    tg-gen-uid)
(define editor-tg-clear-uid  tg-clear-uid)
(define editor-lt-sunx-uid    lt-sunx-uid)
(define editor-lt-suny-uid    lt-suny-uid)
(define editor-lt-sunz-uid    lt-sunz-uid)
(define editor-lt-amb-uid     lt-amb-uid)
(define editor-lt-sunint-uid lt-sunint-uid)
(define editor-lt-sel-uid     lt-sel-uid)
(define editor-lt-px-uid      lt-px-uid)
(define editor-lt-py-uid      lt-py-uid)
(define editor-lt-pz-uid      lt-pz-uid)
(define editor-lt-pr-uid      lt-pr-uid)
(define editor-lt-pg-uid      lt-pg-uid)
(define editor-lt-pb-uid      lt-pb-uid)
(define editor-lt-pint-uid    lt-pint-uid)
(define editor-lt-add-uid     lt-add-uid)
(define editor-lt-del-uid     lt-del-uid)
