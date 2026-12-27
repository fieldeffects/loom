#|
 | editor/texture.scm — the TEXTURE widget (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm. Toggled from the
 | sidebar with the background icon (sb-tex-uid in sidebar.scm).
 | Textboxes are TRANSPARENT: they stamp no SC stencil, so a click on a
 | caption resolves to the panel's carrier entity — i.e. it counts as a click on
 | the widget itself (not on any control).
 |
 | Holds the TEXTURE switch, the TEX radio grid, the UV MAPPING radio and the
 | BORDER BLEND controls: ON loads the albedo textures assets/1.png and
 | assets/2.png (one per texture index — the TEX radio picks which index the
 | brush stamps as the material id; a net part whose cells carry material n
 | is drawn with n.png). Textures live on the net mesh, never on the field's
 | plane layers. The FILL button (droplet icon, right of the TEX grid) stamps
 | a 1-cell layer of the SELECTED texture index on top of the existing terrain
 | (one new solid cell above the topmost solid cell of every non-empty
 | column).
 |
 | The TEX grid is 16 bare radio checkboxes (group 4), 2 rows x 8 columns, NO
 | captions — slot i sits at column (i mod 8), row (i div 8). Slots 1..6 are
 | usable (assets/1.png .. 6.png); slots 7..16 are RADIO|TRANSPARENT
 | placeholders (drawn, but hit-test passes through, so they cannot be
 | selected; the host polls only tex1..tex6 anyway).
 |
 | The mapping radio picks how world position maps to texture uv:
 |   PLANAR    — one projection on the world XY plane (z is up), the image
 |               stretches once across the world bounds
 |   TRIPLANAR — all three projections (XY/XZ/YZ), blended by the surface
 |               normal's dominant axis (kills the smearing on steep faces)
 | BLEND smooths the border between texture slots: ON mixes the quad's slot
 | (its material id) with the blend-neighbour slot by a per-vertex weight
 | (the fraction of the OTHER material around the vertex, baked in at
 | extraction) instead of the hard per-quad material pick — works for any
 | pair of slots, not just 1/2; the BLEND slider sets the neighbourhood
 | radius in cells (0 = off, 2 = widest, halo-limited). A change queues a
 | full remesh.
 |
 | LAYOUT: derives from common.scm rules. Row map: 0 TEXTURE toggle,
 | 1..2 TEX radio grid (16) + the FILL button right after it, 3..4 mapping
 | radio (group 3), 5 BLEND toggle, 6 BLEND width slider.
 |#

(define texture-id (encode-uid mt-texture 0 pt-node 0))
(define tx-texture-uid      (encode-uid mt-texture 0 pt-control 1))
(define tx-map-planar-uid   (encode-uid mt-texture 0 pt-control 2))
(define tx-map-tri-uid      (encode-uid mt-texture 0 pt-control 3))
(define tx-blend-uid        (encode-uid mt-texture 0 pt-control 4))
(define tx-blendw-uid       (encode-uid mt-texture 0 pt-control 5))
;; The TEX grid: pt-control 6..21 (slot i -> 6+i); the first six are published
;; by name for the C host.
(define tx-tex1-uid         (encode-uid mt-texture 0 pt-control 6))
(define tx-tex2-uid         (encode-uid mt-texture 0 pt-control 7))
(define tx-tex3-uid         (encode-uid mt-texture 0 pt-control 8))
(define tx-tex4-uid         (encode-uid mt-texture 0 pt-control 9))
(define tx-tex5-uid         (encode-uid mt-texture 0 pt-control 10))
(define tx-tex6-uid         (encode-uid mt-texture 0 pt-control 11))
;; FILL button: droplet-icon sprite button right after the TEX grid — a
;; square whose side is the grid's height (2 rows), stamping a 1-cell layer
;; of the selected TEX index above the existing terrain.
(define tx-fill-uid         (encode-uid mt-texture 0 pt-control 22))
;; Grid geometry, shared by the descriptor below: 8 columns x 2 rows of
;; ui-check squares from (ui-pad, ui-row 1).
(define tx-grid-cols 8)
(define tx-grid-rows 2)
(define tx-grid-x    (+ ui-pad (* tx-grid-cols (+ ui-check ui-gap))))   ; right after the grid
(define tx-grid-y    (ui-row 1))
(define tx-grid-side (+ (* tx-grid-rows ui-check) (* (- tx-grid-rows 1) ui-gap)))  ; grid height
(define tx-texture-label-uid (encode-uid mt-texture 0 pt-text 1))
(define tx-map-planar-label-uid (encode-uid mt-texture 0 pt-text 2))
(define tx-map-tri-label-uid    (encode-uid mt-texture 0 pt-text 3))
(define tx-blend-label-uid  (encode-uid mt-texture 0 pt-text 4))
(define tx-blendw-label-uid (encode-uid mt-texture 0 pt-text 5))

;; The 16-slot TEX radio grid: 8 columns x 2 rows starting at (ui-pad, ui-row 1),
;; no captions. Slot i: uid pt-control (+ 6 i), group 4, dv 1 only for slot 1.
;; Slots 1..6 (i < 6) are live radios; slots 7..16 are TRANSPARENT placeholders.
(define (tx-tex-grid)
  (let loop ((i 0) (acc '()))
    (if (= i 16)
        (apply append (reverse acc))
        (let* ((col   (modulo i 8))
               (row   (quotient i 8))
               (x     (+ ui-pad (* col (+ ui-check ui-gap))))
               (top   (ui-row (+ 1 row)))
               (uid   (encode-uid mt-texture 0 pt-control (+ 6 i)))
               (flags (if (< i 6) RADIO (logior RADIO TRANSPARENT))))
          (loop (+ i 1)
                (cons (list (ui-check-at texture-id uid x top 4 (if (= i 0) 1 0) flags))
                      acc))))))

;; Content width = the label+slider+readout column (the BLEND slider row needs
;; it, same as the brush widget so the left-docked panels align); the TEX grid
;; (8*ui-check + 7*ui-gap = 94 px) fits inside with room to spare.
(define tx-content-w (+ ui-label-w ui-gap ui-slider-w ui-gap ui-val-w))
(define texture-width  (+ ui-pad tx-content-w ui-pad))
(define texture-height (+ (ui-row 6) ui-row-h ui-pad))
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
      ;; Rows 1..2, right after the TEX grid — FILL: sprite button with the
      ;; droplet icon (the host attaches the sprite; pt-control 22, after the
      ;; 16 TEX grid radios 6..21). A square whose side equals the grid's
      ;; height, vertically spanning both grid rows.
      (list
        (sector ID: tx-fill-uid NodeID: texture-id
                Left: tx-grid-x Top: tx-grid-y
                Width: tx-grid-side Height: tx-grid-side
                Type: ST_SPRITE_BUTTON DefaultValue: 0
                CoreType: F_CT_CONTROL Flags: 0))
      ;; Rows 1..2 — the TEX radio grid: 16 caption-less radios, 8 per row
      ;; (group 4); slots 1..6 clickable (assets/1.png..6.png), the rest
      ;; TRANSPARENT.
      (tx-tex-grid)
      ;; Rows 3..4 — the uv mapping radio group 3 (the core enforces
      ;; exclusivity): PLANAR (default) / TRIPLANAR.
      (ui-check-label texture-id tx-map-planar-uid tx-map-planar-label-uid "PLANAR" ui-pad (ui-row 3) 3 1)
      (ui-check-label texture-id tx-map-tri-uid tx-map-tri-label-uid "TRIPLANAR" ui-pad (ui-row 4) 3 0)
      ;; Row 5 — BLEND: plain toggle (not a radio). ON smooths the border
      ;; between the quad's texture slot and its blend-neighbour slot.
      (ui-toggle-label texture-id tx-blend-uid tx-blend-label-uid "BLEND" ui-pad (ui-row 5) 0)
      ;; Row 6 — BLEND width: the material-neighbourhood radius in cells the
      ;; blend weight is computed over at extraction (an amount -> ribbon).
      ;; 0 = hard border; 2 = widest (the extraction halo limit).
      (ui-ribbon-label-slider texture-id tx-blendw-label-uid tx-blendw-uid "BLEND" (ui-row 6)
                       ui-slider-w 1.0 0.0 2.0 0.25 0.05)))))
