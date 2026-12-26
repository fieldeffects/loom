#|
 | editor/toolbar.scm — the toolbar node type (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to the viewport below.
 |
 | LAYOUT: same vertical organization as lights.scm / terragen.scm — every
 | Left/Top/Width/Height derives from the layout rules in common.scm (ui-pad,
 | ui-row, ui-gap, ui-btn-h, ui-next-x, …). Unlike the slider panels, the
 | toolbar's widest row is a TEXT line: FPS / stats show up to TEXTBOX_SIZE-1
 | glyphs at ui-text-h (8px) each, so the panel width is
 |   max(text line, label+gap+slider+gap+value-readout) + side padding
 | with the text line named as a grid multiple — the only named length.
 | Button rows exactly fill the content width. No magic numbers.
 |
 | Row map: 0 FPS, 1 stats, 3 BRUSH slider, 5..6 ADD/SUB radio,
 | 8 VIEW + mode label, 9 NORM slider, 11..12 MESH radio, 13 SAVE/LOAD,
 | 15 TEXTURE toggle.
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
 |   FPS / STATS — per-frame readout lines (the host sets them via
 |            field_set_text_data)
 |   Terrain generation lives in the dedicated terragen node (terragen.scm).
 |#

(define toolbar-id     #x200)
(define tb-norm-uid      #x203)
(define tb-norm-label-uid #x207)
(define tb-fps-uid     #x204)
(define tb-add-uid     #x205)
(define tb-sub-uid     #x206)
(define tb-brush-uid   #x208)
(define tb-brush-label-uid #x209)
(define tb-view-uid    #x20c)
(define tb-save-uid    #x20d)
(define tb-load-uid    #x20e)
(define tb-stats-uid   #x20f)
(define tb-add-label-uid  #x210)
(define tb-sub-label-uid  #x211)
(define tb-view-cap-uid  #x213)
(define tb-save-cap-uid  #x214)
(define tb-load-cap-uid  #x215)
(define tb-mode-uid      #x216)
(define tb-snets-uid     #x217)
(define tb-dcon-uid      #x218)
(define tb-snets-label-uid #x219)
(define tb-dcon-label-uid  #x21a)
(define tb-texture-uid      #x21b)
(define tb-texture-label-uid #x21c)

;; Widest text line: TEXTBOX_SIZE-1 = 31 glyphs * ui-text-h (8px) = 248px,
;; named as a grid multiple (ui-u 124).
(define tb-line-w    (ui-u 124))
;; Content width = widest of the text lines and the label+slider+readout column.
(define tb-content-w (max tb-line-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w)))
;; Panel size from the rules: content width + side padding; height = top of
;; the last row (TEXTURE on ui-row 15) + element height + bottom padding.
(define toolbar-width  (+ ui-pad tb-content-w ui-pad))
(define toolbar-height (+ (ui-row 15) ui-check ui-pad))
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
      ;; Row 0 — FPS readout; row 1 — per-frame stats line (both span the full
      ;; content row; the host sets them via field_set_text_data).
      (list (ui-text toolbar-id tb-fps-uid "FPS --" ui-pad (ui-row 0) tb-content-w))
      (list (ui-text toolbar-id tb-stats-uid "" ui-pad (ui-row 1) tb-content-w))
      ;; Row 3 — BRUSH radius slider (label column + control column).
      ;; min = 1.0 — one cell, the smallest stamp that changes any cell
      ;; (matches EDITOR_BRUSH_RADIUS_MIN in editor.h)
      ;; BRUSH radius is an amount (cells) -> ribbon slider
      (ui-ribbon-label-slider toolbar-id tb-brush-label-uid tb-brush-uid "BRUSH" (ui-row 3)
                       ui-slider-w 2.5 1.0 8.0 0.25 0.05)
      ;; Rows 5..6 — the brush-mode radio group 1 (the core enforces
      ;; exclusivity).
      (ui-check-label toolbar-id tb-add-uid tb-add-label-uid "ADD" ui-pad (ui-row 5) 1 1)
      (ui-check-label toolbar-id tb-sub-uid tb-sub-label-uid "SUB" ui-pad (ui-row 6) 1 0)
      ;; Row 8 — VIEW button + the current mode label, filling the content row.
      (ui-button toolbar-id tb-view-uid tb-view-cap-uid "VIEW" ui-pad (ui-row 8) tb-btn-w)
      (list (ui-text toolbar-id tb-mode-uid "LIT" tb-mode-x (ui-row 8) tb-btn-w))
      ;; Row 9 — NORM: the normal gradient step h (cells; label column +
      ;; control column, like BRUSH). The host copies it into the active
      ;; extractor's scratch (SNetsCtx / DConCtx) on every remesh.
      (ui-label-slider toolbar-id tb-norm-label-uid tb-norm-uid "NORM" (ui-row 9)
                       ui-slider-w 0.5 0.1 2.0 0.05 0.01)
      ;; Rows 11..12 — the extractor radio group 2 (the core enforces
      ;; exclusivity): SNETS = Naive Surface Nets (default), DCON = Dual
      ;; Contouring with QEF. The host switches on change (full remesh).
      (ui-check-label toolbar-id tb-snets-uid tb-snets-label-uid "SNETS" ui-pad (ui-row 11) 2 1)
      (ui-check-label toolbar-id tb-dcon-uid tb-dcon-label-uid "DCON" ui-pad (ui-row 12) 2 0)
      ;; Row 13 — SAVE / LOAD, filling the content row.
      (ui-button toolbar-id tb-save-uid tb-save-cap-uid "SAVE" tb-save-x (ui-row 13) tb-btn-w)
      (ui-button toolbar-id tb-load-uid tb-load-cap-uid "LOAD" tb-load-x (ui-row 13) tb-btn-w)
      ;; Row 15 — TEXTURE: plain toggle (not a radio) — ON loads test.png
      ;; onto the mesh renderer as the albedo texture.
      (ui-toggle-label toolbar-id tb-texture-uid tb-texture-label-uid "TEXTURE" ui-pad (ui-row 15) 0))))
