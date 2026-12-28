#|
 | editor/placeholder.scm — generic placeholder panel node type (one node
 | type per file).
 |
 | Loaded last by init.scm, after every widget module, so it can reference
 | their heights. It occupies the remaining left-column space: placed flush
 | right of the sidebar strip, directly under the last widget (terragen),
 | extending to the bottom of the window. Pure filler — no controls, no
 | sidebar toggle; it is always visible.
 |#
(define placeholder-id (encode-uid mt-placeholder 0 pt-node 0))

;; Same width formula as the other panels (label column + gap + slider + gap
;; + value readout + padding).
(define placeholder-width (+ ui-pad ui-label-w ui-gap ui-slider-w ui-gap ui-val-w ui-pad))
;; Height = window height minus the whole panel stack above it.
(define placeholder-height
  (- *editor-height*
     (+ stats-height toolbar-height mesh-height texture-height
        lights-height terragen-height)))
(define placeholder-anchors ANCHOR_NONE)

(define (placeholder-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      placeholder-id
          Width:   placeholder-width
          Height:  placeholder-height
          Type:    ST_NODE
          Label:   "PLACEHOLDER"
          Flags:   0)))))
