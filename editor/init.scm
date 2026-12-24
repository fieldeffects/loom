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

;; Panels are docked with the shared layout margin (common.scm); the
;; terragen panel hugs the right edge (clamped so it stays on screen).
(define editor-toolbar-node (load-module "toolbar"))
(place-node editor-toolbar-node ui-margin ui-margin)

(define editor-terragen-node (load-module "terragen"))
(place-node editor-terragen-node
            (max ui-margin (- *editor-width* terragen-width ui-margin))
            ui-margin)

;; Handles published for the C host (read back via s7_name_to_value).
(define editor-viewport-uid viewport-uid)
(define editor-fps-uid      tb-fps-uid)
(define editor-add-uid      tb-add-uid)
(define editor-sub-uid      tb-sub-uid)
(define editor-paint-uid    tb-paint-uid)
(define editor-brush-uid     tb-brush-uid)
(define editor-mat-uid       tb-mat-uid)
(define editor-view-uid      tb-view-uid)
(define editor-mode-uid      tb-mode-uid)
(define editor-save-uid      tb-save-uid)
(define editor-load-uid      tb-load-uid)
(define editor-stats-uid     tb-stats-uid)
(define editor-tg-maxh-uid   tg-maxh-uid)
(define editor-tg-feature-uid tg-feature-uid)
(define editor-tg-seed-uid   tg-seed-uid)
(define editor-tg-rocks-uid  tg-rocks-uid)
(define editor-tg-gen-uid    tg-gen-uid)
(define editor-tg-clear-uid  tg-clear-uid)
