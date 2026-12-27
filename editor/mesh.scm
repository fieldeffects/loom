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
 | readout, the NORM gradient-step slider, the SNETS/DCON extractor radio,
 | and SAVE/LOAD. The brush widget is toolbar.scm; the TEXTURE switch is
 | texture.scm; FPS/stats readouts are stats.scm.
 |
 | LAYOUT: same rules as the other panels — every Left/Top/Width/Height
 | derives from common.scm (ui-pad, ui-row, ui-gap, ui-btn-h, ui-next-x, …).
 | Row map: 0 VIEW + mode label, 1 NORM slider, 2..3 SNETS/DCON radio,
 | 4 SAVE/LOAD. No magic numbers.
 |
 | Controls (the C host polls these via editor_poll_mesh; see editor.h):
 |   VIEW   — cycles the render views; current mode shows in me-mode-uid
 |   NORM   — normal gradient step h slider (cells; both extractors)
 |   SNETS / DCON — radio group 2: the iso-extractor; switching = full remesh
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
(define me-norm-label-uid (encode-uid mt-mesh 0 pt-text 1))
(define me-view-cap-uid  (encode-uid mt-mesh 0 pt-text 2))
(define me-save-cap-uid  (encode-uid mt-mesh 0 pt-text 3))
(define me-load-cap-uid  (encode-uid mt-mesh 0 pt-text 4))
(define me-mode-uid      (encode-uid mt-mesh 0 pt-text 5))
(define me-snets-label-uid (encode-uid mt-mesh 0 pt-text 6))
(define me-dcon-label-uid  (encode-uid mt-mesh 0 pt-text 7))

;; Content width = the label+slider+readout column (same as the brush
;; widget, so the left-docked panels align).
(define me-content-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; Panel size: height = top of the last row (SAVE/LOAD on ui-row 4) + button
;; height + bottom padding.
(define mesh-width  (+ ui-pad me-content-w ui-pad))
(define mesh-height (+ (ui-row 4) ui-btn-h ui-pad))
(define mesh-anchors ANCHOR_NONE)

;; The button rows exactly fill the content row: (width - 2*pad - gap) / 2.
(define me-btn-w   (/ (- mesh-width (* 2 ui-pad) ui-gap) 2))
(define me-save-x  ui-pad)
(define me-load-x  (ui-next-x me-save-x me-btn-w))
(define me-mode-x  (ui-next-x ui-pad me-btn-w))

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
      ;; Row 0 — VIEW button + the current mode label, filling the content row.
      (ui-button mesh-id me-view-uid me-view-cap-uid "VIEW" ui-pad (ui-row 0) me-btn-w)
      (list (ui-text mesh-id me-mode-uid "LIT" me-mode-x (ui-row 0) me-btn-w))
      ;; Row 1 — NORM: the normal gradient step h (cells; label column +
      ;; control column). The host copies it into the active extractor's
      ;; scratch (SNetsCtx / DConCtx) on every remesh.
      (ui-label-slider mesh-id me-norm-label-uid me-norm-uid "NORM" (ui-row 1)
                       ui-slider-w 0.5 0.1 2.0 0.05 0.01)
      ;; Rows 2..3 — the extractor radio group 2 (the core enforces
      ;; exclusivity): SNETS = Naive Surface Nets (default), DCON = Dual
      ;; Contouring with QEF. The host switches on change (full remesh).
      (ui-check-label mesh-id me-snets-uid me-snets-label-uid "SNETS" ui-pad (ui-row 2) 2 1)
      (ui-check-label mesh-id me-dcon-uid me-dcon-label-uid "DCON" ui-pad (ui-row 3) 2 0)
      ;; Row 4 — SAVE / LOAD, filling the content row.
      (ui-button mesh-id me-save-uid me-save-cap-uid "SAVE" me-save-x (ui-row 4) me-btn-w)
      (ui-button mesh-id me-load-uid me-load-cap-uid "LOAD" me-load-x (ui-row 4) me-btn-w))))
