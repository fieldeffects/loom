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

;; Panels stack FLUSH right of the sidebar strip — no window margin and no
;; gaps between widgets (x = sidebar-width, each top = previous bottom+1),
;; top to bottom: stats, the brush widget (toolbar), the mesh/tools widget,
;; the texture widget, the lights panel, the terragen panel.
(define editor-stats-node (load-module "stats"))
(place-node editor-stats-node sidebar-width 0)

(define editor-toolbar-node (load-module "toolbar"))
(place-node editor-toolbar-node sidebar-width stats-height)

(define editor-mesh-node (load-module "mesh"))
(place-node editor-mesh-node sidebar-width (+ stats-height toolbar-height))

(define editor-texture-node (load-module "texture"))
(place-node editor-texture-node sidebar-width
            (+ stats-height toolbar-height mesh-height))

;; The lights panel stacks in the left column, right after the texture widget.
(define editor-lights-node (load-module "lights"))
(place-node editor-lights-node sidebar-width
            (+ stats-height toolbar-height mesh-height texture-height))

;; The terragen panel stacks in the left column, right under the lights panel.
(define editor-terragen-node (load-module "terragen"))
(place-node editor-terragen-node sidebar-width
            (+ stats-height toolbar-height mesh-height texture-height
               lights-height))

;; The generic placeholder panel fills the remaining left-column space,
;; flush under the terragen panel, down to the bottom of the window.
(define editor-placeholder-node (load-module "placeholder"))
(place-node editor-placeholder-node sidebar-width
            (+ stats-height toolbar-height mesh-height texture-height
               lights-height terragen-height))

;; Handles published for the C host (read back via s7_name_to_value).
(define editor-viewport-uid viewport-uid)
(define editor-sidebar-tb-uid sb-tb-uid)
(define editor-sidebar-mesh-uid sb-mesh-uid)
(define editor-sidebar-tex-uid sb-tex-uid)
(define editor-sidebar-stats-uid sb-stats-uid)
(define editor-sidebar-lights-uid sb-lights-uid)
(define editor-sidebar-terr-uid sb-terr-uid)
(define editor-fps-uid      st-fps-uid)
(define editor-add-uid      tb-add-uid)
(define editor-sub-uid      tb-sub-uid)
(define editor-snets-uid    me-snets-uid)
(define editor-dcon-uid     me-dcon-uid)
(define editor-texture-uid  tx-texture-uid)
(define editor-tex-planar-uid tx-map-planar-uid)
(define editor-tex-tri-uid    tx-map-tri-uid)
(define editor-tex-blend-uid  tx-blend-uid)
(define editor-tex-blendw-uid tx-blendw-uid)
(define editor-tex1-uid     tx-tex1-uid)
(define editor-tex2-uid     tx-tex2-uid)
(define editor-tex3-uid     tx-tex3-uid)
(define editor-tex4-uid     tx-tex4-uid)
(define editor-tex5-uid     tx-tex5-uid)
(define editor-tex6-uid     tx-tex6-uid)
(define editor-fill-uid     tx-fill-uid)
(define editor-brush-uid     tb-brush-uid)
(define editor-freeze-uid    tb-freeze-uid)
(define editor-shape-circle-uid tb-shape-circle-uid)
(define editor-shape-square-uid tb-shape-square-uid)
(define editor-cong-uid      tb-cong-uid)
(define editor-view-uid      me-view-uid)
(define editor-voxw-uid      me-voxw-uid)
(define editor-voxo-uid      me-voxo-uid)
(define editor-mode-uid      me-mode-uid)
(define editor-norm-uid      me-norm-uid)
(define editor-wpow-uid      me-wpow-uid)
(define editor-proj-uid      me-proj-uid)
(define editor-style-smooth-uid  me-style-smooth-uid)
(define editor-style-strict-uid  me-style-strict-uid)
(define editor-style-crystal-uid me-style-crystal-uid)
(define editor-save-uid      me-save-uid)
(define editor-load-uid      me-load-uid)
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
(define editor-lt-list-uid    lt-list-uid)
(define editor-lt-px-uid      lt-px-uid)
(define editor-lt-py-uid      lt-py-uid)
(define editor-lt-pz-uid      lt-pz-uid)
(define editor-lt-pr-uid      lt-pr-uid)
(define editor-lt-pg-uid      lt-pg-uid)
(define editor-lt-pb-uid      lt-pb-uid)
(define editor-lt-pint-uid    lt-pint-uid)
(define editor-lt-add-uid     lt-add-uid)
(define editor-lt-del-uid     lt-del-uid)
(define editor-lt-gizmo-uid   lt-gizmo-uid)
