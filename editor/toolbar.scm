#|
 | editor/toolbar.scm — the BRUSH widget (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT: they stamp no SC stencil, so a click on a
 | caption resolves to the panel's carrier entity — i.e. it counts as a click on
 | the widget itself (not on any control).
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
 | Row map: 0 BRUSH slider, 1..2 ADD/SUB radio + four 24 px icon squares at
 | the right end of rows 1..2, left-to-right: SHAPE (circle/square), CONG
 | (congruent-to, freeze-mode only) and FREEZE (stack-push).
 |
 | Controls (the C host polls these; see editor/editor.h):
 |   BRUSH   — brush radius slider (world units, ribbon: an amount)
 |   ADD / SUB — radio group 1: the active brush (draw / carve)
 |   SHAPE   — radio group 5 (circle.svg default / square.svg): the brush
 |             footprint — circle (ball / disc) or square (cube / slab)
 |   CONG    — sprite toggle (congruent-to icon), FREEZE-mode only: the
 |             1-layer stamp follows the terrain height per column (does
 |             nothing over empty columns)
 |   FREEZE  — sprite toggle (stack-push icon): when ON, ADD/SUB stamp only a
 |             1-voxel-thick layer (the BRUSH slider still sets the XY radius)
 | The TEX texture-index picker lives in the texture widget (texture.scm).
 |#

(define toolbar-id     (encode-uid mt-toolbar 0 pt-node 0))
(define tb-add-uid     (encode-uid mt-toolbar 0 pt-control 1))
(define tb-sub-uid     (encode-uid mt-toolbar 0 pt-control 2))
(define tb-brush-uid   (encode-uid mt-toolbar 0 pt-control 3))
(define tb-freeze-uid  (encode-uid mt-toolbar 0 pt-control 4))   ; FREEZE toggle (stack-push icon)
(define tb-shape-circle-uid (encode-uid mt-toolbar 0 pt-control 5))   ; SHAPE radio: circular brush (circle icon)
(define tb-shape-square-uid (encode-uid mt-toolbar 0 pt-control 6))   ; SHAPE radio: square brush (square icon)
(define tb-cong-uid     (encode-uid mt-toolbar 0 pt-control 7))   ; CONG toggle (congruent-to icon, freeze-mode only)
(define tb-brush-label-uid (encode-uid mt-toolbar 0 pt-text 1))
(define tb-add-label-uid  (encode-uid mt-toolbar 0 pt-text 2))
(define tb-sub-label-uid  (encode-uid mt-toolbar 0 pt-text 3))

;; Content width = the label+slider+readout column.
(define tb-content-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; Panel size from the rules: content width + side padding; height = top of
;; the last row (row 2) + element height + bottom padding (the SHAPE/FREEZE
;; icon squares span rows 1..2).
(define toolbar-width  (+ ui-pad tb-content-w ui-pad))
(define toolbar-height (+ (ui-row 2) ui-check ui-pad))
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
      ;; Rows 1..2, right end — four 24 px icon squares (side = the two radio
      ;; rows' height, like the FILL button), left-to-right:
      ;;   circle, square — the brush-SHAPE radio group 5 (the core enforces
      ;;                    exclusivity; the host attaches the icon sprites;
      ;;                    CIRCLE is the default)
      ;;   congruent-to   — the CONG toggle (FREEZE-mode only; plain flip)
      ;;   stack-push     — the FREEZE toggle (plain flip, no RADIO)
      (let* ((side  (+ (* 2 ui-check) ui-gap))
             (x-frz (- toolbar-width ui-pad side))
             (x-cng (- x-frz side ui-gap))
             (x-sq  (- x-cng side ui-gap))
             (x-ci  (- x-sq side ui-gap)))
        (list
          (sector ID: tb-shape-circle-uid NodeID: toolbar-id
                  Left: x-ci Top: (ui-row 1)
                  Width: side Height: side
                  Type: ST_SPRITE_CHECKBOX DefaultValue: 1 RadioID: 5
                  CoreType: F_CT_CONTROL Flags: RADIO)
          (sector ID: tb-shape-square-uid NodeID: toolbar-id
                  Left: x-sq Top: (ui-row 1)
                  Width: side Height: side
                  Type: ST_SPRITE_CHECKBOX DefaultValue: 0 RadioID: 5
                  CoreType: F_CT_CONTROL Flags: RADIO)
          (sector ID: tb-cong-uid NodeID: toolbar-id
                  Left: x-cng Top: (ui-row 1)
                  Width: side Height: side
                  Type: ST_SPRITE_CHECKBOX DefaultValue: 0
                  CoreType: F_CT_CONTROL Flags: 0)
          (sector ID: tb-freeze-uid NodeID: toolbar-id
                  Left: x-frz Top: (ui-row 1)
                  Width: side Height: side
                  Type: ST_SPRITE_CHECKBOX DefaultValue: 0
                  CoreType: F_CT_CONTROL Flags: 0))))))
