#|
 | editor/sidebar.scm — the left-edge sidebar node type (one node type per file).
 |
 | Loaded by init.scm after common.scm. A narrow strip glued to the LEFT
 | window border and stretched to the FULL window height via the field
 | ResizeFlags anchors (LEFT|TOP|BOTTOM keep the width, follow the height).
 |
 | Width 36 px = (ui-u 18) — a grid multiple, no magic number.
 |
 | Purpose: show/hide the other left-docked panels. Toggles: sb-tb-uid
 | (toolbar panel) and sb-stats-uid (stats panel). The C host polls them
 | (editor_poll_sidebar in editor/editor.h) and flips the panel nodes'
 | visibility. Each toggle is an ST_SPRITE_CHECKBOX: the host attaches a
 | 2-frame sprite whose frames show the icon assets/ui/icons/<name>.png
 | (pencil.png / graph.png; box-downscaled to fill the whole sprite frame,
 | recolored since the icons are black-on-transparent). The sprite is 2 px
 | smaller than the toggle button and drawn centred in it; the glyph shows
 | in BOTH states — OFF tinted pal-icon-dim (#x3A4E58, dimmed but still
 | brighter than the button bg #x2E3C43), ON tinted pal-gray (#x546E7A); a
 | procedural circle is the fallback when the PNG is absent.
 |#
(define sidebar-id     (encode-uid mt-sidebar 0 pt-node 0))
(define sb-tb-uid      (encode-uid mt-sidebar 0 pt-control 1))   ; toolbar toggle (pencil icon)
(define sb-stats-uid   (encode-uid mt-sidebar 0 pt-control 2))   ; stats panel toggle (graph icon)

(define sidebar-width  (ui-u 18))             ; 36 px strip
(define sidebar-height *editor-height*)       ; re-anchored to the window height anyway
(define sidebar-anchors (logior ANCHOR_LEFT ANCHOR_TOP ANCHOR_BOTTOM))

;; Checkboxes on this panel are SQUARES with side = panel width - 4,
;; centered horizontally: side 32, left offset (36-32)/2 = 2.
(define sb-check-side (- sidebar-width 4))
(define sb-check-x    (/ (- sidebar-width sb-check-side) 2))
;; Rows pitch by the checkbox size so the squares never overlap.
(define sb-pitch      (+ sb-check-side ui-gap))
(define (sb-row n)     (+ sb-check-x (* n sb-pitch)))

(define (sidebar-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      sidebar-id
          Width:   sidebar-width
          Height:  sidebar-height
          Type:    ST_NODE
          Label:   "SIDEBAR"
          Flags:   0
        ))
      ;; Row 0 — the toolbar show/hide toggle: a SPRITE checkbox (no RADIO
      ;; flag, so each click flips it), square side = panel width - 4, centered
      ;; in the strip. The host attaches a 2-frame sprite (off/on) per toggle:
      ;; pencil icon for this one, graph icon for the stats toggle below.
      (list
        (sector ID: sb-tb-uid NodeID: sidebar-id
                Left: sb-check-x Top: (sb-row 0)
                Width: sb-check-side Height: sb-check-side
                Type: ST_SPRITE_CHECKBOX DefaultValue: 1
                CoreType: F_CT_CONTROL Flags: 0))
      ;; Row 1 — the stats panel show/hide toggle (graph icon).
      (list
        (sector ID: sb-stats-uid NodeID: sidebar-id
                Left: sb-check-x Top: (sb-row 1)
                Width: sb-check-side Height: sb-check-side
                Type: ST_SPRITE_CHECKBOX DefaultValue: 1
                CoreType: F_CT_CONTROL Flags: 0)))))
