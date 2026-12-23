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
(define loom-materials
  (list
    (list 1 0.88 0.55 0.82 0.55 0.0)   ; biolume pink
    (list 2 0.76 0.91 0.55 0.70 0.0)  ; moss green
    (list 3 0.51 0.67 1.00 0.45 0.1)  ; wet stone blue
    (list 4 1.00 0.80 0.42 0.60 0.0)  ; amber
    (list 5 0.97 0.55 0.42 0.50 0.0)  ; coral
    (list 6 0.51 1.00 0.85 0.35 0.6)  ; chrome mint (test/ball)
  ))
