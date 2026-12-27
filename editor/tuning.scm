#|
 | editor/tuning.scm — engine tuning table for the mesh slice (s7 content
 | plane, AGENTS.md §3.2 / §7: Scheme defines WHAT the numbers are; the C
 | host reads them back through s7_name_to_value after loading).
 |
 | The host reads: loom-sun (light direction, normalised), loom-ambient,
 | loom-sun-intensity, loom-brush-radius, loom-brush-material, and the
 | loom-materials table (id, r, g, b, roughness, metallic) that feeds the
 | GPU material uniform and the software palette.
 |#

;; Directional light: unit vector TOWARD the light.
(define loom-sun (list 0.45 -0.30 0.84))

;; Ambient and sun intensity (Lambert term scale).
(define loom-ambient 0.30)
(define loom-sun-intensity 1.0)

;; Brush defaults (the toolbar controls override these at runtime).
(define loom-brush-radius 2.5)
(define loom-brush-material 1)

;; Material table: (id red green blue roughness metallic).
;; roughness 0 = mirror-sharp specular, 1 = diffuse-only.
;; Texture-index materials 1..6 share one neutral grey albedo on purpose:
;; the albedo multiplies the per-slot texture (1.png .. 6.png), so distinct
;; colours would tint the textures differently — the texture itself should
;; speak. A real material editor comes later.
(define loom-materials
  (list
    (list 1 0.75 0.75 0.75 0.55 0.0)   ; grey (texture index 1)
    (list 2 0.75 0.75 0.75 0.70 0.0)   ; grey (texture index 2)
    (list 3 0.75 0.75 0.75 0.45 0.1)   ; grey (texture index 3)
    (list 4 0.75 0.75 0.75 0.60 0.0)   ; grey (texture index 4)
    (list 5 0.75 0.75 0.75 0.50 0.0)   ; grey (texture index 5)
    (list 6 0.75 0.75 0.75 0.35 0.6)   ; grey (texture index 6)
  ))
