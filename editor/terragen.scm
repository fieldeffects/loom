#|
 | editor/terragen.scm — the terrain generator node type (one node per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to whatever is below.
 |
 | LAYOUT: every Left/Top/Width/Height derives from the layout rules in
 | common.scm (ui-unit/ui-u grid, ui-pad, ui-row, ui-label-w, ui-slider-w,
 | ui-btn-h, …) — the buttons' width is computed from the panel width, so
 | no length is named here at all. No magic numbers.
 |
 | Controls (the C host polls these; see editor/editor.h):
 |   SIZE X   — workspace x extent in cells (applied on GENERATE: the world
 |   SIZE Y     is resized to it and the terrain spans it; 32..2048, max
 |              2048 for now)
 |   MAX H    — max terrain height slider (cells; terrain spans ~2..MAX H)
 |   FEATURE  — noise feature size slider (cells; bigger = broader hills)
 |   SEED     — deterministic PRNG seed (same seed -> identical terrain)
 |   ROCKS    — number of boulders scattered on the surface
 |   The whole terrain is ONE uniform material — the toolbar's MAT slider
 |   (read at GENERATE time), no per-elevation banding.
 |   GENERATE — resize the world to SIZE X/Y (if changed), clear the volume
 |              and generate terrain from the parameters
 |   CLEAR    — clear the volume (back to the empty grid)
 |#

(define terragen-id     (encode-uid mt-terragen 0 pt-node 0))
(define tg-title-uid   (encode-uid mt-terragen 0 pt-text 1))
(define tg-sizex-label-uid (encode-uid mt-terragen 0 pt-text 2))
(define tg-sizex-uid   (encode-uid mt-terragen 0 pt-control 1))
(define tg-sizey-label-uid (encode-uid mt-terragen 0 pt-text 3))
(define tg-sizey-uid   (encode-uid mt-terragen 0 pt-control 2))
(define tg-maxh-uid    (encode-uid mt-terragen 0 pt-control 3))
(define tg-maxh-label-uid   (encode-uid mt-terragen 0 pt-text 4))
(define tg-feature-uid (encode-uid mt-terragen 0 pt-control 4))
(define tg-feature-label-uid (encode-uid mt-terragen 0 pt-text 5))
(define tg-seed-uid    (encode-uid mt-terragen 0 pt-control 5))
(define tg-seed-label-uid   (encode-uid mt-terragen 0 pt-text 6))
(define tg-rocks-uid   (encode-uid mt-terragen 0 pt-control 6))
(define tg-rocks-label-uid (encode-uid mt-terragen 0 pt-text 7))
(define tg-gen-uid     (encode-uid mt-terragen 0 pt-control 7))
(define tg-gen-cap-uid (encode-uid mt-terragen 0 pt-text 8))
(define tg-clear-uid   (encode-uid mt-terragen 0 pt-control 8))
(define tg-clear-cap-uid (encode-uid mt-terragen 0 pt-text 9))

;; Panel size from the rules: width = label column + gap + slider + gap +
;; value readout + side padding, height = 8 rows (title + 6 sliders) +
;; buttons + bottom padding.
(define terragen-width  (+ ui-pad ui-label-w ui-gap ui-slider-w ui-gap ui-val-w ui-pad))
(define terragen-height (+ (ui-row 8) ui-btn-h ui-pad))
(define terragen-anchors ANCHOR_NONE)

(define tg-title-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; The two buttons exactly fill the content row: (width - 2*pad - gap) / 2.
(define tg-btn-w (/ (- terragen-width (* 2 ui-pad) ui-gap) 2))

;; Button row x positions.
(define tg-gen-x   ui-pad)
(define tg-clear-x (ui-next-x tg-gen-x tg-btn-w))

(define (terragen-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      terragen-id
          Width:   terragen-width
          Height:  terragen-height
          Type:    ST_NODE
          Label:   "TERRAGEN"
          Flags:   0
        ))
      (list (ui-text terragen-id tg-title-uid "TERRAIN GEN" ui-pad (ui-row 0) tg-title-w))
      ;; terrain size (amounts -> ribbon sliders): coarse drag steps by 16
      ;; cells, wheel fine-tunes by 1
      (ui-ribbon-label-slider terragen-id tg-sizex-label-uid tg-sizex-uid "SIZE X" (ui-row 1)
                       ui-slider-w 128 32 2048 16 1)
      (ui-ribbon-label-slider terragen-id tg-sizey-label-uid tg-sizey-uid "SIZE Y" (ui-row 2)
                       ui-slider-w 128 32 2048 16 1)
      (ui-label-slider terragen-id tg-maxh-label-uid tg-maxh-uid "MAX H" (ui-row 3)
                       ui-slider-w 24 4 40 1 0.1)
      (ui-label-slider terragen-id tg-feature-label-uid tg-feature-uid "FEATURE" (ui-row 4)
                       ui-slider-w 18 8 48 1 0.5)
      (ui-label-slider terragen-id tg-seed-label-uid tg-seed-uid "SEED" (ui-row 5)
                       ui-slider-w 20260101 1 9999999 1 0)
      (ui-ribbon-label-slider terragen-id tg-rocks-label-uid tg-rocks-uid "ROCKS" (ui-row 6)
                       ui-slider-w 20 0 60 1 0)
      (ui-button terragen-id tg-gen-uid tg-gen-cap-uid "GENERATE" tg-gen-x (ui-row 8) tg-btn-w)
      (ui-button terragen-id tg-clear-uid tg-clear-cap-uid "CLEAR" tg-clear-x (ui-row 8) tg-btn-w))))
