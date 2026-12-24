#|
 | editor/toolbar.scm — the toolbar node type (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to the viewport below.
 |
 | LAYOUT: every Left/Top/Width/Height derives from the layout rules in
 | common.scm (ui-unit/ui-u grid, ui-pad, ui-gap, ui-row,
 | ui-next-x, ui-ctrl-x, ui-label-w, …) — the only lengths named below are
 | content widths as grid multiples (tb-*-w = ui-u n). The panel size
 | itself is computed from the widest row. No magic numbers.
 |
 | Controls (the C host polls these; see editor/editor.h):
 |   ADD / SUB / PAINT — radio group 1: the active brush
 |   BRUSH  — brush radius slider (world units)
 |   MAT    — brush material id slider
 |   VIEW   — cycles the debug render modes (the current mode shows in the
 |            dedicated label right of the button: tb-mode-uid; the host
 |            updates it via field_set_text_data)
 |   SAVE/LOAD — write/read the volume as a .manifold asset (loom-save.manifold/)
 |   Terrain generation lives in the dedicated terragen node (terragen.scm).
 |#

(define toolbar-id     #x200)
(define tb-title-uid   #x202)
(define tb-hint-uid    #x203)
(define tb-fps-uid     #x204)
(define tb-add-uid     #x205)
(define tb-sub-uid     #x206)
(define tb-paint-uid   #x207)
(define tb-brush-uid   #x208)
(define tb-brush-label-uid #x209)
(define tb-mat-uid     #x20a)
(define tb-mat-label-uid #x20b)
(define tb-view-uid    #x20c)
(define tb-save-uid    #x20d)
(define tb-load-uid    #x20e)
(define tb-stats-uid   #x20f)
(define tb-add-label-uid  #x210)
(define tb-sub-label-uid  #x211)
(define tb-paint-label-uid #x212)
(define tb-view-cap-uid  #x213)
(define tb-save-cap-uid  #x214)
(define tb-load-cap-uid  #x215)
(define tb-mode-uid      #x216)

;; Content widths — grid multiples (ui-u), the only widths a node script
;; names. Shared button width for the action buttons.
(define tb-title-w (ui-u 85))
(define tb-fps-w (ui-u 45))
(define tb-brush-w (ui-u 60))
(define tb-mat-label-w (ui-u 20))
(define tb-mat-w (ui-u 35))
(define tb-view-w (ui-u 30))
(define tb-mode-w (ui-u 35))
(define tb-btn-w (ui-u 35))          ; SAVE / LOAD share the action-button width
(define tb-save-w tb-btn-w)
(define tb-load-w tb-btn-w)

;; Panel size from the rules: width = widest row (row 2) + side padding,
;; height = last row + its text line + bottom padding.
(define tb-row2-widths (list ui-label-w tb-brush-w tb-mat-label-w tb-mat-w
                            tb-view-w tb-mode-w tb-save-w tb-load-w))
(define toolbar-width  (+ ui-pad (apply + tb-row2-widths)
                           (* ui-gap (- (length tb-row2-widths) 1)) ui-pad))
(define toolbar-height (+ (ui-row 3) ui-row-h ui-pad))
(define toolbar-anchors ANCHOR_NONE)

;; Row 0 x positions: title, fps, then the ADD/SUB/PAINT radio group.
(define tb-title-x ui-pad)
(define tb-fps-x   (ui-next-x tb-title-x tb-title-w))
(define tb-add-x   (ui-next-x tb-fps-x tb-fps-w))
(define tb-sub-x   (ui-next-x (ui-next-x tb-add-x ui-check) ui-label-w))
(define tb-paint-x (ui-next-x (ui-next-x tb-sub-x ui-check) ui-label-w))
;; Row 2 x positions: BRUSH label+slider, MAT label+slider, VIEW, mode label,
;; SAVE, LOAD.
(define tb-brush-l-x ui-pad)
(define tb-brush-x   (ui-next-x tb-brush-l-x ui-label-w))
(define tb-mat-l-x   (ui-next-x tb-brush-x tb-brush-w))
(define tb-mat-x     (ui-next-x tb-mat-l-x tb-mat-label-w))
(define tb-view-x    (ui-next-x tb-mat-x tb-mat-w))
(define tb-mode-x    (ui-next-x tb-view-x tb-view-w))
(define tb-save-x    (ui-next-x tb-mode-x tb-mode-w))
(define tb-load-x    (ui-next-x tb-save-x tb-save-w))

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
      ;; Row 0 — title, fps, brush-mode radio group 1 (the core enforces
      ;; exclusivity).
      (list (ui-text toolbar-id tb-title-uid "LOOM MESH SLICE" tb-title-x (ui-row 0) tb-title-w))
      (list (ui-text toolbar-id tb-fps-uid "FPS --" tb-fps-x (ui-row 0) tb-fps-w))
      (ui-check-label toolbar-id tb-add-uid   tb-add-label-uid   "ADD"   tb-add-x   (ui-row 0) 1 1)
      (ui-check-label toolbar-id tb-sub-uid   tb-sub-label-uid   "SUB"   tb-sub-x   (ui-row 0) 1 0)
      (ui-check-label toolbar-id tb-paint-uid tb-paint-label-uid "PAINT" tb-paint-x (ui-row 0) 1 0)
      ;; Row 1 — the controls hint line, full content width.
      (list (ui-text toolbar-id tb-hint-uid
                     "LMB BRUSH(Z-LOCK)/RMB CARVE/ALT+LMB ROT/SHIFT+LMB ZOOM/MMB PAN/WHEEL SDF-Z/ESC"
                     ui-pad (ui-row 1) (- toolbar-width ui-pad ui-pad)))
      ;; Row 2 — BRUSH slider, MAT slider, VIEW button + mode label, SAVE, LOAD.
      (ui-label-slider toolbar-id tb-brush-label-uid tb-brush-uid "BRUSH" (ui-row 2)
                       tb-brush-w 2.5 0.5 8.0 0.25 0.05)
      (list (ui-text toolbar-id tb-mat-label-uid "MAT" tb-mat-l-x (ui-row 2) tb-mat-label-w))
      (list (ui-slider-at toolbar-id tb-mat-uid tb-mat-x (ui-row 2)
                          tb-mat-w 1 1 6 1 0))
      (ui-button toolbar-id tb-view-uid tb-view-cap-uid "VIEW" tb-view-x (ui-row 2) tb-view-w)
      (list (ui-text toolbar-id tb-mode-uid "LIT" tb-mode-x (ui-row 2) tb-mode-w))
      (ui-button toolbar-id tb-save-uid tb-save-cap-uid "SAVE" tb-save-x (ui-row 2) tb-save-w)
      (ui-button toolbar-id tb-load-uid tb-load-cap-uid "LOAD" tb-load-x (ui-row 2) tb-load-w)
      ;; Row 3 — per-frame stats line (the host sets it via field_set_text_data).
      (list (ui-text toolbar-id tb-stats-uid "" ui-pad (ui-row 3)
                     (- toolbar-width ui-pad ui-pad))))))
