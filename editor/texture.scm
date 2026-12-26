#|
 | editor/texture.scm — the TEXTURE widget (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm. Toggled from the
 | sidebar with the background icon (sb-tex-uid in sidebar.scm).
 | Textboxes are TRANSPARENT so clicks pass through to the viewport below.
 |
 | Holds the TEXTURE switch, the UV MAPPING radio and the BORDER BLEND
 | controls: ON loads the albedo textures assets/1.png and assets/2.png (one
 | per texture index — the brush widget's TEX radio picks which index it
 | stamps as the material id; a net part whose cells carry material n is drawn
 | with n.png). Textures live on the net mesh, never on the field's plane
 | layers. The mapping radio picks how world position maps to texture uv:
 |   PLANAR    — one projection on the world XY plane (z is up), the image
 |               stretches once across the world bounds
 |   TRIPLANAR — all three projections (XY/XZ/YZ), blended by the surface
 |               normal's dominant axis (kills the smearing on steep faces)
 | BLEND smooths the border between the two texture slots: ON mixes slot 1
 | and slot 2 by a per-vertex weight (the fraction of slot-2 material around
 | the vertex, baked in at extraction) instead of the hard per-quad material
 | pick; the BLEND slider sets the neighbourhood radius in cells (0 = off,
 | 2 = widest, halo-limited). A change queues a full remesh.
 |
 | LAYOUT: derives from common.scm rules. Row map: 0 TEXTURE toggle,
 | 1..2 mapping radio (group 3), 3 BLEND toggle, 4 BLEND width slider.
 |#

(define texture-id (encode-uid mt-texture 0 pt-node 0))
(define tx-texture-uid      (encode-uid mt-texture 0 pt-control 1))
(define tx-map-planar-uid   (encode-uid mt-texture 0 pt-control 2))
(define tx-map-tri-uid      (encode-uid mt-texture 0 pt-control 3))
(define tx-blend-uid        (encode-uid mt-texture 0 pt-control 4))
(define tx-blendw-uid       (encode-uid mt-texture 0 pt-control 5))
(define tx-texture-label-uid (encode-uid mt-texture 0 pt-text 1))
(define tx-map-planar-label-uid (encode-uid mt-texture 0 pt-text 2))
(define tx-map-tri-label-uid    (encode-uid mt-texture 0 pt-text 3))
(define tx-blend-label-uid  (encode-uid mt-texture 0 pt-text 4))
(define tx-blendw-label-uid (encode-uid mt-texture 0 pt-text 5))

;; Content width = the label+slider+readout column (the BLEND slider row needs
;; it, same as the brush widget so the left-docked panels align).
(define tx-content-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
(define texture-width  (+ ui-pad tx-content-w ui-pad))
(define texture-height (+ (ui-row 4) ui-row-h ui-pad))
(define texture-anchors ANCHOR_NONE)

(define (texture-descriptor)
  (apply append
    (list
      (list
        (sector
          ID:      texture-id
          Width:   texture-width
          Height:  texture-height
          Type:    ST_NODE
          Label:   "TEXTURE"
          Flags:   0
        ))
      ;; Row 0 — TEXTURE: plain toggle (not a radio).
      (ui-toggle-label texture-id tx-texture-uid tx-texture-label-uid "TEXTURE" ui-pad (ui-row 0) 0)
      ;; Rows 1..2 — the uv mapping radio group 3 (the core enforces
      ;; exclusivity): PLANAR (default) / TRIPLANAR.
      (ui-check-label texture-id tx-map-planar-uid tx-map-planar-label-uid "PLANAR" ui-pad (ui-row 1) 3 1)
      (ui-check-label texture-id tx-map-tri-uid tx-map-tri-label-uid "TRIPLANAR" ui-pad (ui-row 2) 3 0)
      ;; Row 3 — BLEND: plain toggle (not a radio). ON smooths the border
      ;; between texture slot 1 (1.png) and slot 2 (2.png).
      (ui-toggle-label texture-id tx-blend-uid tx-blend-label-uid "BLEND" ui-pad (ui-row 3) 0)
      ;; Row 4 — BLEND width: the material-neighbourhood radius in cells the
      ;; blend weight is computed over at extraction (an amount -> ribbon).
      ;; 0 = hard border; 2 = widest (the extraction halo limit).
      (ui-ribbon-label-slider texture-id tx-blendw-label-uid tx-blendw-uid "BLEND" (ui-row 4)
                       ui-slider-w 1.0 0.0 2.0 0.25 0.05)))))
