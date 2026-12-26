#|
 | editor/toolbar.scm — the toolbar node type (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to the viewport below.
 |
 | LAYOUT: same vertical organization as lights.scm / terragen.scm — every
 | Left/Top/Width/Height derives from the layout rules in common.scm (ui-pad,
 | ui-row, ui-gap, ui-btn-h, ui-next-x, …). The panel width is the
 | label+gap+slider+gap+value-readout column + side padding (the wide
 | FPS/stats text lines live in stats.scm, not here).
 | Button rows exactly fill the content width. No magic numbers.
 |
 | Row map: 1 BRUSH slider, 3..4 ADD/SUB radio, 6 VIEW + mode label,
 | 7 NORM slider, 9..10 MESH radio, 11 SAVE/LOAD, 13 TEXTURE toggle.
 | (FPS/stats readouts moved to the dedicated stats panel — stats.scm.)
 |
 | Controls (the C host polls these; see editor/editor.h):
 |   ADD / SUB — radio group 1: the active brush (draw / carve)
 |   BRUSH  — brush radius slider (world units)
 |   VIEW   — cycles the render views (surface / voxels / the debug
 |            modes); the current mode shows in the text right of the
 |            button: tb-mode-uid (the host updates it via
 |            field_set_text_data)
 |   NORM   — normal gradient step h slider (cells; both extractors)
 |   SNETS / DCON — radio group 2: the iso-extractor (Naive Surface Nets
 |            or Dual Contouring with QEF); switching queues a full remesh
 |   TEXTURE — plain toggle: ON loads assets/test.png as the albedo
 |            texture on the extracted mesh (textures live on the net
 |            mesh, not on the plane layers)
 |   SAVE/LOAD — write/read the volume as a .manifold asset (loom-save.manifold/)
 |   Terrain generation lives in the dedicated terragen node (terragen.scm).
 |   FPS / stats readouts live in the dedicated stats panel (stats.scm),
 |   toggled from the sidebar with the graph icon.
 |#

(define toolbar-id     (encode-uid mt-toolbar 0 pt-node 0))
(define tb-norm-uid      (encode-uid mt-toolbar 0 pt-control 1))
(define tb-norm-label-uid (encode-uid mt-toolbar 0 pt-text 1))
(define tb-add-uid     (encode-uid mt-toolbar 0 pt-control 2))
(define tb-sub-uid     (encode-uid mt-toolbar 0 pt-control 3))
(define tb-brush-uid   (encode-uid mt-toolbar 0 pt-control 4))
(define tb-brush-label-uid (encode-uid mt-toolbar 0 pt-text 2))
(define tb-view-uid    (encode-uid mt-toolbar 0 pt-control 5))
(define tb-save-uid    (encode-uid mt-toolbar 0 pt-control 6))
(define tb-load-uid    (encode-uid mt-toolbar 0 pt-control 7))
(define tb-add-label-uid  (encode-uid mt-toolbar 0 pt-text 3))
(define tb-sub-label-uid  (encode-uid mt-toolbar 0 pt-text 4))
(define tb-view-cap-uid  (encode-uid mt-toolbar 0 pt-text 5))
(define tb-save-cap-uid  (encode-uid mt-toolbar 0 pt-text 6))
(define tb-load-cap-uid  (encode-uid mt-toolbar 0 pt-text 7))
(define tb-mode-uid      (encode-uid mt-toolbar 0 pt-text 8))
(define tb-snets-uid     (encode-uid mt-toolbar 0 pt-control 8))
(define tb-dcon-uid      (encode-uid mt-toolbar 0 pt-control 9))
(define tb-snets-label-uid (encode-uid mt-toolbar 0 pt-text 9))
(define tb-dcon-label-uid  (encode-uid mt-toolbar 0 pt-text 10))
(define tb-texture-uid      (encode-uid mt-toolbar 0 pt-control 10))
(define tb-texture-label-uid (encode-uid mt-toolbar 0 pt-text 11))

;; Content width = the label+slider+readout column (the wide FPS/stats text
;; lines moved to stats.scm).
(define tb-content-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; Panel size from the rules: content width + side padding; height = top of
;; the last row (TEXTURE on ui-row 13) + element height + bottom padding.
(define toolbar-width  (+ ui-pad tb-content-w ui-pad))
(define toolbar-height (+ (ui-row 13) ui-check ui-pad))
(define toolbar-anchors ANCHOR_NONE)

;; The button rows exactly fill the content row: (width - 2*pad - gap) / 2.
(define tb-btn-w   (/ (- toolbar-width (* 2 ui-pad) ui-gap) 2))
(define tb-save-x  ui-pad)
(define tb-load-x  (ui-next-x tb-save-x tb-btn-w))
(define tb-mode-x  (ui-next-x ui-pad tb-btn-w))

(define (toolbar-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      toolbar-id
          Width:   toolbar-width
          Height:  toolbar-height
          Type:    ST_NODE
          Label:   "TOOLBAR"
          Flags:   0
        ))
      ;; Row 1 — BRUSH radius slider (label column + control column).
      ;; min = 1.0 — one cell, the smallest stamp that changes any cell
      ;; (matches EDITOR_BRUSH_RADIUS_MIN in editor.h)
      ;; BRUSH radius is an amount (cells) -> ribbon slider
      (ui-ribbon-label-slider toolbar-id tb-brush-label-uid tb-brush-uid "BRUSH" (ui-row 1)
                       ui-slider-w 2.5 1.0 8.0 0.25 0.05)
      ;; Rows 3..4 — the brush-mode radio group 1 (the core enforces
      ;; exclusivity).
      (ui-check-label toolbar-id tb-add-uid tb-add-label-uid "ADD" ui-pad (ui-row 3) 1 1)
      (ui-check-label toolbar-id tb-sub-uid tb-sub-label-uid "SUB" ui-pad (ui-row 4) 1 0)
      ;; Row 6 — VIEW button + the current mode label, filling the content row.
      (ui-button toolbar-id tb-view-uid tb-view-cap-uid "VIEW" ui-pad (ui-row 6) tb-btn-w)
      (list (ui-text toolbar-id tb-mode-uid "LIT" tb-mode-x (ui-row 6) tb-btn-w))
      ;; Row 7 — NORM: the normal gradient step h (cells; label column +
      ;; control column, like BRUSH). The host copies it into the active
      ;; extractor's scratch (SNetsCtx / DConCtx) on every remesh.
      (ui-label-slider toolbar-id tb-norm-label-uid tb-norm-uid "NORM" (ui-row 7)
                       ui-slider-w 0.5 0.1 2.0 0.05 0.01)
      ;; Rows 9..10 — the extractor radio group 2 (the core enforces
      ;; exclusivity): SNETS = Naive Surface Nets (default), DCON = Dual
      ;; Contouring with QEF. The host switches on change (full remesh).
      (ui-check-label toolbar-id tb-snets-uid tb-snets-label-uid "SNETS" ui-pad (ui-row 9) 2 1)
      (ui-check-label toolbar-id tb-dcon-uid tb-dcon-label-uid "DCON" ui-pad (ui-row 10) 2 0)
      ;; Row 11 — SAVE / LOAD, filling the content row.
      (ui-button toolbar-id tb-save-uid tb-save-cap-uid "SAVE" tb-save-x (ui-row 11) tb-btn-w)
      (ui-button toolbar-id tb-load-uid tb-load-cap-uid "LOAD" tb-load-x (ui-row 11) tb-btn-w)
      ;; Row 13 — TEXTURE: plain toggle (not a radio) — ON loads test.png
      ;; onto the mesh renderer as the albedo texture.
      (ui-toggle-label toolbar-id tb-texture-uid tb-texture-label-uid "TEXTURE" ui-pad (ui-row 13) 0))))
