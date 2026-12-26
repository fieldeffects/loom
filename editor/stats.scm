#|
 | editor/stats.scm — the stats panel node type (one node type per file).
 |
 | Loaded by init.scm after common.scm. Holds the per-frame readouts that
 | used to sit at the top of the toolbar: FPS (row 0) and the stats line
 | (row 1), both set by the host via field_set_text_data. Docked top-left,
 | right of the sidebar strip; the sidebar's graph-icon toggle shows/hides
 | it (editor_poll_sidebar in editor/editor.h).
 |
 | Width: the widest line is TEXTBOX_SIZE-1 = 31 glyphs * ui-text-h (8px)
 | = 248px, named as a grid multiple (ui-u 124) — the only named length.
 |#
(define stats-id     (encode-uid mt-stats 0 pt-node 0))
(define st-fps-uid   (encode-uid mt-stats 0 pt-text 1))
(define st-stats-uid (encode-uid mt-stats 0 pt-text 2))

(define st-line-w    (ui-u 124))                       ; 31 glyphs * 8 px
(define stats-width  (+ ui-pad st-line-w ui-pad))
(define stats-height (+ (ui-row 1) ui-row-h ui-pad))  ; 2 text rows + padding
(define stats-anchors ANCHOR_NONE)

(define (stats-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      stats-id
          Width:   stats-width
          Height:  stats-height
          Type:    ST_NODE
          Label:   "STATS"
          Flags:   0
        ))
      ;; Row 0 — FPS readout; row 1 — per-frame stats line (the host sets both
      ;; via field_set_text_data).
      (list (ui-text stats-id st-fps-uid "FPS --" ui-pad (ui-row 0) st-line-w))
      (list (ui-text stats-id st-stats-uid "" ui-pad (ui-row 1) st-line-w)))))
