#|\r
 | editor/lights.scm — the LIGHTS panel node type (one node per file).\r
 |\r
 | Loaded by the host after common.scm, before init.scm.\r
 | Textboxes are TRANSPARENT so clicks pass through to whatever is below.\r
 |\r
 | LAYOUT: every Left/Top/Width/Height derives from the layout rules in\r
 | common.scm (ui-unit/ui-u grid, ui-pad, ui-row, ui-label-w, ui-slider-w,\r
 | ui-btn-h, …) — the buttons' width is computed from the panel width, so\r
 | no length is named here at all. No magic numbers.\r
 |\r
 | Controls (the C host polls these; see editor/editor.h):\r
 |   SUN  — SX/SY/SZ direction sliders (normalised by the host), SUN INT\r
 |          intensity, AMB ambient\r
 |   POINT — PT SEL selects which point light is edited (0..3), PT X/Y/Z\r
 |           its world position, PR/PG/PB its colour, P INT its intensity;\r
 |           ADD POINT appends a new light (default above the origin) and\r
 |           selects it, DEL POINT removes the selected one\r
 |#

(define lights-id     (encode-uid mt-lights 0 pt-node 0))
(define lt-title-uid  (encode-uid mt-lights 0 pt-text 1))
(define lt-sunx-uid    (encode-uid mt-lights 0 pt-control 1))
(define lt-suny-uid    (encode-uid mt-lights 0 pt-control 2))
(define lt-sunz-uid    (encode-uid mt-lights 0 pt-control 3))
(define lt-amb-uid     (encode-uid mt-lights 0 pt-control 4))
(define lt-sunint-uid  (encode-uid mt-lights 0 pt-control 5))
(define lt-list-uid    (encode-uid mt-lights 0 pt-control 6))   ; LIGHTS LIST (ST_LISTVIEW)
(define lt-px-uid      (encode-uid mt-lights 0 pt-control 7))
(define lt-py-uid      (encode-uid mt-lights 0 pt-control 8))
(define lt-pz-uid      (encode-uid mt-lights 0 pt-control 9))
(define lt-pr-uid      (encode-uid mt-lights 0 pt-control 10))
(define lt-pg-uid      (encode-uid mt-lights 0 pt-control 11))
(define lt-pb-uid      (encode-uid mt-lights 0 pt-control 12))
(define lt-pint-uid    (encode-uid mt-lights 0 pt-control 13))
(define lt-add-uid     (encode-uid mt-lights 0 pt-control 14))
(define lt-add-cap-uid (encode-uid mt-lights 0 pt-text 15))
(define lt-del-uid     (encode-uid mt-lights 0 pt-control 15))
(define lt-del-cap-uid (encode-uid mt-lights 0 pt-text 16))

(define lt-sunx-label-uid (encode-uid mt-lights 0 pt-text 2))
(define lt-suny-label-uid (encode-uid mt-lights 0 pt-text 3))
(define lt-sunz-label-uid (encode-uid mt-lights 0 pt-text 4))
(define lt-amb-label-uid  (encode-uid mt-lights 0 pt-text 5))
(define lt-sunint-label-uid (encode-uid mt-lights 0 pt-text 6))
(define lt-px-label-uid   (encode-uid mt-lights 0 pt-text 8))
(define lt-py-label-uid   (encode-uid mt-lights 0 pt-text 9))
(define lt-pz-label-uid   (encode-uid mt-lights 0 pt-text 10))
(define lt-pr-label-uid   (encode-uid mt-lights 0 pt-text 11))
(define lt-pg-label-uid   (encode-uid mt-lights 0 pt-text 12))
(define lt-pb-label-uid   (encode-uid mt-lights 0 pt-text 13))
(define lt-pint-label-uid (encode-uid mt-lights 0 pt-text 14))

;; Panel size from the rules: width = label column + gap + slider + gap +
;; value readout + side padding, height = 18 rows (title + 5 sun + 7 point
;; sliders + 2-row light list + buttons) + bottom padding.
(define lights-width  (+ ui-pad ui-label-w ui-gap ui-slider-w ui-gap ui-val-w ui-pad))
(define lights-height (+ (ui-row 18) ui-btn-h ui-pad))
(define lights-anchors ANCHOR_NONE)

(define lt-title-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; The two buttons exactly fill the content row: (width - 2*pad - gap) / 2.
;; The light list spans rows 15..16, right above the ADD/DEL buttons:
;; height = 2 pitches + one row (3 visible list rows of 10 px with the gaps).
(define lt-list-h (+ (* 2 ui-row-pitch) ui-row-h))
(define lt-btn-w (/ (- lights-width (* 2 ui-pad) ui-gap) 2))
(define lt-add-x ui-pad)
(define lt-del-x (ui-next-x lt-add-x lt-btn-w))

(define (lights-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      lights-id
          Width:   lights-width
          Height:  lights-height
          Type:    ST_NODE
          Label:   "LIGHTS"
          Flags:   0
        ))
      (list (ui-text lights-id lt-title-uid "LIGHTS" ui-pad (ui-row 0) lt-title-w))
      (ui-label-slider lights-id lt-sunx-label-uid lt-sunx-uid "SUN X" (ui-row 2)
                       ui-slider-w 0.45 -1 1 0.05 0.01)
      (ui-label-slider lights-id lt-suny-label-uid lt-suny-uid "SUN Y" (ui-row 3)
                       ui-slider-w -0.30 -1 1 0.05 0.01)
      (ui-label-slider lights-id lt-sunz-label-uid lt-sunz-uid "SUN Z" (ui-row 4)
                       ui-slider-w 0.84 -1 1 0.05 0.01)
      (ui-label-slider lights-id lt-sunint-label-uid lt-sunint-uid "SUN INT" (ui-row 5)
                       ui-slider-w 1.0 0 3 0.1 0.01)
      (ui-label-slider lights-id lt-amb-label-uid lt-amb-uid "AMB" (ui-row 6)
                       ui-slider-w 0.30 0 1 0.05 0.01)
      ;; Rows 15..16 — the LIGHTS LIST (ListView plugin): "Sun", "Point 1".. ;
      ;; the host fills the items and maps row selection to light_sel;
      ;; it sits directly above the ADD/DEL buttons
      (list (sector ID: lt-list-uid NodeID: lights-id
                    Left: ui-pad Top: (ui-row 15)
                    Width: lt-title-w Height: lt-list-h
                    Type: ST_LISTVIEW CoreType: F_CT_CONTROL Flags: 0))
      ;; PT X/Y/Z are positions (amounts) -> ribbon
      (ui-ribbon-label-slider lights-id lt-px-label-uid lt-px-uid "PT X" (ui-row 8)
                       ui-slider-w 0 -64 64 1 0.1)
      (ui-ribbon-label-slider lights-id lt-py-label-uid lt-py-uid "PT Y" (ui-row 9)
                       ui-slider-w 0 -64 64 1 0.1)
      (ui-ribbon-label-slider lights-id lt-pz-label-uid lt-pz-uid "PT Z" (ui-row 10)
                       ui-slider-w 24 0 48 1 0.1)
      (ui-label-slider lights-id lt-pr-label-uid lt-pr-uid "PT R" (ui-row 11)
                       ui-slider-w 1.0 0 1 0.05 0.01)
      (ui-label-slider lights-id lt-pg-label-uid lt-pg-uid "PT G" (ui-row 12)
                       ui-slider-w 1.0 0 1 0.05 0.01)
      (ui-label-slider lights-id lt-pb-label-uid lt-pb-uid "PT B" (ui-row 13)
                       ui-slider-w 1.0 0 1 0.05 0.01)
      (ui-label-slider lights-id lt-pint-label-uid lt-pint-uid "PT INT" (ui-row 14)
                       ui-slider-w 1.0 0 4 0.1 0.01)
      (ui-button lights-id lt-add-uid lt-add-cap-uid "ADD POINT" lt-add-x (ui-row 18) lt-btn-w)
      (ui-button lights-id lt-del-uid lt-del-cap-uid "DEL POINT" lt-del-x (ui-row 18) lt-btn-w))))
