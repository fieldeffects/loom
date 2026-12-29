#|
 | editor/mesh.scm — the MESH/TOOLS widget (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm. Toggled from the
 | sidebar with the chart-candle icon (sb-mesh-uid in sidebar.scm).
 | Textboxes are TRANSPARENT: they stamp no SC stencil, so a click on a
 | caption resolves to the panel's carrier entity — i.e. it counts as a click on
 | the widget itself (not on any control).
 |
 | Everything that is NOT a brush control lives here: the VIEW cycle + mode
 | readout, the voxel-wireframe overlay toggle (hexagon-3d icon), the NORM
 | gradient-step slider, the SNETS/DCON extractor radio, and SAVE/LOAD. The
 | brush widget is toolbar.scm; the TEXTURE switch is texture.scm; FPS/stats
 | readouts are stats.scm.
 |
 | LAYOUT: same rules as the other panels — every Left/Top/Width/Height
 | derives from common.scm (ui-pad, ui-row, ui-gap, ui-btn-h, ui-next-x, …).
 | Row map: 0 VIEW + mode label + VOXWIRE icon square (spans rows 0..1 at the
 | right end), 2 NORM slider, 3..4 SNETS/DCON radio, 5 SAVE/LOAD,
 | 6 VOX OPACITY slider, 7 WPOW slider, 8 PROJ slider, 9 STYLE radio (one row).
 | No magic numbers.
 |
 | Controls (the C host polls these via editor_poll_mesh; see editor.h):
 |   VIEW    — cycles the render views; current mode shows in me-mode-uid
 |   VOXWIRE — sprite toggle (hexagon-3d icon): draws the occupied cells as a
 |             WIREFRAME overlay on top of the current view (every mode)
 |   OPACITY — slider (grip): the wire overlay's alpha, 0..1 (default 0.5)
 |   NORM   — normal gradient step h slider (cells; both extractors)
 |   SNETS / DCON — radio group 2: the iso-extractor; switching = full remesh
 |   WPOW   — slider (grip): dcon QEF per-edge sharpness exponent |n.e|^p,
 |             0..4 (default 0 = uniform weights); DCON only; full remesh
 |   PROJ   — slider (ribbon, a COUNT of Newton refinement steps): snets
 |             vertex projection onto the trilinear iso-surface, 0..2 (default
 |             0 = plain crossing average); SNETS only; full remesh
 |   STYLE  — radio group 5 on one row: SMOOTH (default) / STRICT / CRYSTAL —
 |             geometry+normal style of the ACTIVE extractor (STRICT: dominant-
 |             axis normals + vertices snapped to cell-boundary planes;
 |             CRYSTAL: normals snapped to 26 crystal directions + flat facets);
 |             switching = full remesh
 |   SAVE/LOAD — write/read the volume as a .manifold asset
 | Clicking the panel's BARE FRAME (or a caption) does NOTHING — panel clicks
 | are inert; only clicking a control itself fires it (see editor_press).
 |#

(define mesh-id     (encode-uid mt-mesh 0 pt-node 0))
(define me-view-uid    (encode-uid mt-mesh 0 pt-control 1))
(define me-save-uid    (encode-uid mt-mesh 0 pt-control 2))
(define me-load-uid    (encode-uid mt-mesh 0 pt-control 3))
(define me-norm-uid    (encode-uid mt-mesh 0 pt-control 4))
(define me-snets-uid   (encode-uid mt-mesh 0 pt-control 5))
(define me-dcon-uid    (encode-uid mt-mesh 0 pt-control 6))
(define me-voxw-uid    (encode-uid mt-mesh 0 pt-control 7))   ; VOXWIRE toggle (hexagon-3d icon)
(define me-voxo-uid    (encode-uid mt-mesh 0 pt-control 8))   ; VOX OPACITY slider (wire overlay alpha)
(define me-wpow-uid    (encode-uid mt-mesh 0 pt-control 9))   ; WPOW slider (dcon QEF per-edge weight exponent)
(define me-proj-uid    (encode-uid mt-mesh 0 pt-control 10))  ; PROJ slider (snets Newton projection steps, 0..2)
(define me-style-smooth-uid  (encode-uid mt-mesh 0 pt-control 11))  ; STYLE radio group 5: SMOOTH (default)
(define me-style-strict-uid  (encode-uid mt-mesh 0 pt-control 12))  ; STRICT (axis-snapped)
(define me-style-crystal-uid (encode-uid mt-mesh 0 pt-control 13))  ; CRYSTAL (crystal-axis facets)
(define me-norm-label-uid (encode-uid mt-mesh 0 pt-text 1))
(define me-view-cap-uid  (encode-uid mt-mesh 0 pt-text 2))
(define me-save-cap-uid  (encode-uid mt-mesh 0 pt-text 3))
(define me-load-cap-uid  (encode-uid mt-mesh 0 pt-text 4))
(define me-mode-uid      (encode-uid mt-mesh 0 pt-text 5))
(define me-snets-label-uid (encode-uid mt-mesh 0 pt-text 6))
(define me-dcon-label-uid  (encode-uid mt-mesh 0 pt-text 7))
(define me-voxo-label-uid  (encode-uid mt-mesh 0 pt-text 8))
(define me-wpow-label-uid  (encode-uid mt-mesh 0 pt-text 9))
(define me-proj-label-uid  (encode-uid mt-mesh 0 pt-text 10))
(define me-style-smooth-label-uid  (encode-uid mt-mesh 0 pt-text 11))
(define me-style-strict-label-uid  (encode-uid mt-mesh 0 pt-text 12))
(define me-style-crystal-label-uid (encode-uid mt-mesh 0 pt-text 13))

;; Content width = the label+slider+readout column (same as the brush
;; widget, so the left-docked panels align).
(define me-content-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; Panel size: height = top of the last row (STYLE on ui-row 9) + element
;; height + bottom padding.
(define mesh-width  (+ ui-pad me-content-w ui-pad))
(define mesh-height (+ (ui-row 9) ui-row-h ui-pad))
(define mesh-anchors ANCHOR_NONE)

;; Row 0 — the VOXWIRE icon square sits at the right end, spanning rows 0..1
;; (side = two check rows + the gap, like the brush widget's icon squares);
;; the VIEW button + mode label share what is left of row 0. The rows below
;; (NORM, radios, SAVE/LOAD) span the full content row as before.
(define me-side    (+ (* 2 ui-check) ui-gap))
(define me-voxw-x  (- mesh-width ui-pad me-side))
(define me-btn-w   (/ (- mesh-width (* 2 ui-pad) ui-gap) 2))         ; SAVE/LOAD row: full content row
(define me-btn0-w  (/ (- (- me-voxw-x ui-gap ui-pad) ui-gap) 2))      ; row 0: left of the icon square
(define me-save-x  ui-pad)
(define me-load-x  (ui-next-x me-save-x me-btn-w))
(define me-mode-x  (ui-next-x ui-pad me-btn0-w))
;; Row 9 — the STYLE radio group 5 fits on ONE row (checkbox + label + gap
;; each): SMOOTH at the left, STRICT and CRYSTAL after it.
(define me-style1-x (ui-next-x (ui-next-x ui-pad ui-check) ui-label-w))
(define me-style2-x (ui-next-x (ui-next-x me-style1-x ui-check) ui-label-w))

(define (mesh-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      mesh-id
          Width:   mesh-width
          Height:  mesh-height
          Type:    ST_NODE
          Label:   "MESH"
          Flags:   0
        ))
      ;; Row 0 — VIEW button + the current mode label + the VOXWIRE toggle at
      ;; the right end (icon square spanning rows 0..1).
      (ui-button mesh-id me-view-uid me-view-cap-uid "VIEW" ui-pad (ui-row 0) me-btn0-w)
      (list (ui-text mesh-id me-mode-uid "LIT" me-mode-x (ui-row 0) me-btn0-w))
      (list (sector ID: me-voxw-uid NodeID: mesh-id
                    Left: me-voxw-x Top: (ui-row 0)
                    Width: me-side Height: me-side
                    Type: ST_SPRITE_CHECKBOX DefaultValue: 0
                    CoreType: F_CT_CONTROL Flags: 0))
      ;; Row 2 — NORM: the normal gradient step h (cells; label column +
      ;; control column). The host copies it into the active extractor's
      ;; scratch (SNetsCtx / DConCtx) on every remesh.
      (ui-label-slider mesh-id me-norm-label-uid me-norm-uid "NORM" (ui-row 2)
                       ui-slider-w 0.5 0.1 2.0 0.05 0.01)
      ;; Rows 3..4 — the extractor radio group 2 (the core enforces
      ;; exclusivity): SNETS = Naive Surface Nets (default), DCON = Dual
      ;; Contouring with QEF. The host switches on change (full remesh).
      (ui-check-label mesh-id me-snets-uid me-snets-label-uid "SNETS" ui-pad (ui-row 3) 2 1)
      (ui-check-label mesh-id me-dcon-uid me-dcon-label-uid "DCON" ui-pad (ui-row 4) 2 0)
      ;; Row 5 — SAVE / LOAD, filling the content row.
      (ui-button mesh-id me-save-uid me-save-cap-uid "SAVE" me-save-x (ui-row 5) me-btn-w)
      (ui-button mesh-id me-load-uid me-load-cap-uid "LOAD" me-load-x (ui-row 5) me-btn-w)
      ;; Row 6 — VOX OPACITY: wire-overlay alpha 0..1 (an amount of strength ->
      ;; grip slider), default 0.5 = 50% transparent.
      (ui-label-slider mesh-id me-voxo-label-uid me-voxo-uid "OPACITY" (ui-row 6)
                       ui-slider-w 0.5 0.0 1.0 0.05 0.01)
      ;; Row 7 — WPOW: dcon QEF per-edge sharpness weight exponent
      ;; |n.e|^p (how strongly face-piercing edges dominate the QEF ->
      ;; grip), 0..4, default 0 = uniform weights (bitwise classic).
      (ui-label-slider mesh-id me-wpow-label-uid me-wpow-uid "WPOW" (ui-row 7)
                       ui-slider-w 0.0 0.0 4.0 0.5 0.1)
      ;; Row 8 — PROJ: snets Newton/gradient-projection refinement steps on
      ;; the crossing-average vertex (a COUNT -> ribbon), 0..2 integer,
      ;; default 0 = plain crossing average (bitwise classic).
      (ui-ribbon-label-slider mesh-id me-proj-label-uid me-proj-uid "PROJ" (ui-row 8)
                       ui-slider-w 0.0 0.0 2.0 1.0 0.0)
      ;; Row 9 — STYLE radio group 5 on ONE row: SMOOTH (default) / STRICT /
      ;; CRYSTAL geometry+normal styles for the active extractor. The host
      ;; switches on change (full remesh).
      (ui-check-label mesh-id me-style-smooth-uid me-style-smooth-label-uid "SMOOTH" ui-pad (ui-row 9) 5 1)
      (ui-check-label mesh-id me-style-strict-uid me-style-strict-label-uid "STRICT" me-style1-x (ui-row 9) 5 0)
      (ui-check-label mesh-id me-style-crystal-uid me-style-crystal-label-uid "CRYSTAL" me-style2-x (ui-row 9) 5 0))))
