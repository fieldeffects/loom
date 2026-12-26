#|
 | editor/toolbar.scm — the BRUSH widget (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to the viewport below.
 |
 | This widget holds ONLY the brush controls: the BRUSH radius slider and the
 | ADD/SUB brush-mode radio. Everything else moved out: mesh/view/save
 | controls live in mesh.scm (chart-candle icon), the TEXTURE switch in
 | texture.scm (background icon), FPS/stats readouts in stats.scm (graph
 | icon) — each is a separate left-docked panel toggled from the sidebar.
 |
 | LAYOUT: every Left/Top/Width/Height derives from the layout rules in
 | common.scm (ui-pad, ui-row, ui-gap, ui-check, …). The panel width is the
 | label+gap+slider+gap+value-readout column + side padding. No magic numbers.
 |
 | Row map: 0 BRUSH slider, 1..2 ADD/SUB radio, 3..4 TEX radio.
 |
 | Controls (the C host polls these; see editor/editor.h):
 |   BRUSH   — brush radius slider (world units, ribbon: an amount)
 |   ADD / SUB — radio group 1: the active brush (draw / carve)
 |   TEX 1 / TEX 2 — radio group 4: the texture index the brush stamps as
 |             the cells' material id — net parts drawn with 1 render with
 |             assets/1.png, parts drawn with 2 with assets/2.png
 |#

(define toolbar-id     (encode-uid mt-toolbar 0 pt-node 0))
(define tb-add-uid     (encode-uid mt-toolbar 0 pt-control 1))
(define tb-sub-uid     (encode-uid mt-toolbar 0 pt-control 2))
(define tb-brush-uid   (encode-uid mt-toolbar 0 pt-control 3))
(define tb-tex1-uid    (encode-uid mt-toolbar 0 pt-control 4))
(define tb-tex2-uid    (encode-uid mt-toolbar 0 pt-control 5))
(define tb-brush-label-uid (encode-uid mt-toolbar 0 pt-text 1))
(define tb-add-label-uid  (encode-uid mt-toolbar 0 pt-text 2))
(define tb-sub-label-uid  (encode-uid mt-toolbar 0 pt-text 3))
(define tb-tex1-label-uid (encode-uid mt-toolbar 0 pt-text 4))
(define tb-tex2-label-uid (encode-uid mt-toolbar 0 pt-text 5))

;; Content width = the label+slider+readout column.
(define tb-content-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; Panel size from the rules: content width + side padding; height = top of
;; the last row (TEX 2 on ui-row 4) + element height + bottom padding.
(define toolbar-width  (+ ui-pad tb-content-w ui-pad))
(define toolbar-height (+ (ui-row 4) ui-check ui-pad))
(define toolbar-anchors ANCHOR_NONE)

(define (toolbar-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      toolbar-id
          Width:   toolbar-width
          Height:  toolbar-height
          Type:    ST_NODE
          Label:   "BRUSH"
          Flags:   0
        ))
      ;; Row 0 — BRUSH radius slider (label column + control column).
      ;; min = 1.0 — one cell, the smallest stamp that changes any cell
      ;; (matches EDITOR_BRUSH_RADIUS_MIN in editor.h)
      ;; BRUSH radius is an amount (cells) -> ribbon slider
      (ui-ribbon-label-slider toolbar-id tb-brush-label-uid tb-brush-uid "BRUSH" (ui-row 0)
                       ui-slider-w 2.5 1.0 8.0 0.25 0.05)
      ;; Rows 1..2 — the brush-mode radio group 1 (the core enforces
      ;; exclusivity).
      (ui-check-label toolbar-id tb-add-uid tb-add-label-uid "ADD" ui-pad (ui-row 1) 1 1)
      (ui-check-label toolbar-id tb-sub-uid tb-sub-label-uid "SUB" ui-pad (ui-row 2) 1 0)
      ;; Rows 3..4 — the texture-index radio group 4: the material id (and
      ;; texture slot) the brush stamps — 1 -> assets/1.png, 2 -> assets/2.png
      ;; on the extracted net mesh (default 1, matches loom-brush-material).
      (ui-check-label toolbar-id tb-tex1-uid tb-tex1-label-uid "TEX 1" ui-pad (ui-row 3) 4 1)
      (ui-check-label toolbar-id tb-tex2-uid tb-tex2-label-uid "TEX 2" ui-pad (ui-row 4) 4 0))))
