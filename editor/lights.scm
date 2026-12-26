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

(define lights-id     #x400)
(define lt-title-uid  #x402)
(define lt-sunx-uid    #x403)
(define lt-suny-uid    #x404)
(define lt-sunz-uid    #x405)
(define lt-amb-uid     #x406)
(define lt-sunint-uid  #x407)
(define lt-sel-uid     #x408)
(define lt-px-uid      #x409)
(define lt-py-uid      #x40a)
(define lt-pz-uid      #x40b)
(define lt-pr-uid      #x40c)
(define lt-pg-uid      #x40d)
(define lt-pb-uid      #x40e)
(define lt-pint-uid    #x40f)
(define lt-add-uid     #x410)
(define lt-add-cap-uid #x411)
(define lt-del-uid     #x412)
(define lt-del-cap-uid #x413)

(define lt-sunx-label-uid #x420)
(define lt-suny-label-uid #x421)
(define lt-sunz-label-uid #x422)
(define lt-amb-label-uid  #x423)
(define lt-sunint-label-uid #x424)
(define lt-sel-label-uid  #x425)
(define lt-px-label-uid   #x426)
(define lt-py-label-uid   #x427)
(define lt-pz-label-uid   #x428)
(define lt-pr-label-uid   #x429)
(define lt-pg-label-uid   #x42a)
(define lt-pb-label-uid   #x42b)
(define lt-pint-label-uid #x42c)

;; Panel size from the rules: width = label column + gap + slider + gap +
;; value readout + side padding, height = 15 rows (title + 5 sun + 8 point
;; sliders + buttons) + bottom padding.
(define lights-width  (+ ui-pad ui-label-w ui-gap ui-slider-w ui-gap ui-val-w ui-pad))
(define lights-height (+ (ui-row 17) ui-btn-h ui-pad))
(define lights-anchors ANCHOR_NONE)

(define lt-title-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
;; The two buttons exactly fill the content row: (width - 2*pad - gap) / 2.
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
      ;; PT SEL / PT X/Y/Z are an index and positions (amounts) -> ribbon
      (ui-ribbon-label-slider lights-id lt-sel-label-uid lt-sel-uid "PT SEL" (ui-row 8)
                       ui-slider-w 0 0 3 1 0)
      (ui-ribbon-label-slider lights-id lt-px-label-uid lt-px-uid "PT X" (ui-row 9)
                       ui-slider-w 0 -64 64 1 0.1)
      (ui-ribbon-label-slider lights-id lt-py-label-uid lt-py-uid "PT Y" (ui-row 10)
                       ui-slider-w 0 -64 64 1 0.1)
      (ui-ribbon-label-slider lights-id lt-pz-label-uid lt-pz-uid "PT Z" (ui-row 11)
                       ui-slider-w 24 0 48 1 0.1)
      (ui-label-slider lights-id lt-pr-label-uid lt-pr-uid "PT R" (ui-row 12)
                       ui-slider-w 1.0 0 1 0.05 0.01)
      (ui-label-slider lights-id lt-pg-label-uid lt-pg-uid "PT G" (ui-row 13)
                       ui-slider-w 1.0 0 1 0.05 0.01)
      (ui-label-slider lights-id lt-pb-label-uid lt-pb-uid "PT B" (ui-row 14)
                       ui-slider-w 1.0 0 1 0.05 0.01)
      (ui-label-slider lights-id lt-pint-label-uid lt-pint-uid "PT INT" (ui-row 15)
                       ui-slider-w 1.0 0 4 0.1 0.01)
      (ui-button lights-id lt-add-uid lt-add-cap-uid "ADD POINT" lt-add-x (ui-row 17) lt-btn-w)
      (ui-button lights-id lt-del-uid lt-del-cap-uid "DEL POINT" lt-del-x (ui-row 17) lt-btn-w))))
