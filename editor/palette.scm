#|
 | editor/palette.scm — THE UI palette (dedicated colour file).
 |
 | Every UI colour in the editor comes from here: the C host reads these
 | defines back after loading (s7_name_to_value) and applies them to the
 | viewport + markers (see editor/editor.h: editor_read_palette). The field
 | GUI library's built-in palette enum (field/geometry.h) carries the same
 | values; the headless suite pins the two together so they cannot drift.
 |
 | Colours are 0xRRGGBBAA hex literals. Add new UI colours HERE, never as raw
 | hex in C.
 |
 | Loaded by the host after tuning.scm, before the node scripts.
 |#

(define pal-background           #x1E272CFF)  ; Background (library enum BACKGROUND=0x263238FF is covered by the viewport fill; the editor canvas uses pal-editor-bg below)
(define pal-foreground           #xB0BEC5FF)  ; Foreground
(define pal-text                 #x607D8BFF)  ; Text
(define pal-selection-background #x546E7AFF)  ; Selection Background
(define pal-selection-foreground #xFFFFFFFF)  ; Selection Foreground
(define pal-buttons              #x2E3C43FF)  ; Buttons
(define pal-second-background    #x32424AFF)  ; Second Background
(define pal-disabled             #x415967FF)  ; Disabled
(define pal-contrast             #x1E272CFF)  ; Contrast
(define pal-active               #x314549FF)  ; Active
(define pal-border               #x2A373EFF)  ; Border
(define pal-highlight            #x425B67FF)  ; Highlight
(define pal-tree                 #x546E7A70)  ; Tree (semi-transparent)
(define pal-notifications        #x1E272CFF)  ; Notifications
(define pal-accent               #x009688FF)  ; Accent Color
(define pal-excluded             #x2E3C43FF)  ; Excluded Files Color

(define pal-green                #xC3E88DFF)  ; Green Color
(define pal-yellow               #xFFCB6BFF)  ; Yellow Color
(define pal-blue                 #x82AAFFFF)  ; Blue Color
(define pal-red                  #xF07178FF)  ; Red Color
(define pal-purple               #xC792EAFF)  ; Purple Color
(define pal-orange               #xF78C6CFF)  ; Orange Color
(define pal-cyan                 #x89DDFFFF)  ; Cyan Color
(define pal-gray                 #x546E7AFF)  ; Gray Color
(define pal-white                #xEEFFFFFF)  ; White/Black Color

(define pal-error                #xFF5370FF)  ; Error Color
(define pal-comments             #x546E7AFF)  ; Comments Color
(define pal-variables            #xEEFFFFFF)  ; Variables Color
(define pal-links                #x80CBC4FF)  ; Links Color
(define pal-functions            #x82AAFFFF)  ; Functions Color
(define pal-keywords             #xC792EAFF)  ; Keywords Color
(define pal-tags                 #xF07178FF)  ; Tags Color
(define pal-strings              #xC3E88DFF)  ; Strings Color
(define pal-operators            #x89DDFFFF)  ; Operators Color
(define pal-attributes           #xFFCB6BFF)  ; Attributes Color
(define pal-numbers              #xF78C6CFF)  ; Numbers Color
(define pal-parameters           #xF78C6CFF)  ; Parameters Color

;; editor canvas + viewport grid (editor-side only, not in the library enum)
(define pal-editor-bg            #x141A1FFF)  ; editor canvas background — darker than pal-contrast
(define pal-grid                 #x2E3C43FF)  ; viewport ground grid MAJOR lines (every 4 cells)
;; sidebar icon OFF-state tint: a grey between pal-second-background and
;; pal-highlight, still brighter than the button bg (editor-side only)
(define pal-icon-dim             #x3A4E58FF)
;; light markers (point lights + sun gizmo): pal-green = selected, pal-accent = non-selected
;; coordinate-axis markers drawn on the field at the selected light (Blender
;; convention): X = red, Y = green, Z = blue — aliases of the entries above
(define pal-axis-x pal-red)
(define pal-axis-y pal-green)
(define pal-axis-z pal-blue)

;; canvas grid lines (field library palette entries; pal-minor is also the
;; viewport ground grid's UNIT lines — one line per cell, the basic unit)
(define pal-minor                #x232935FF)  ; minor grid lines / viewport unit grid
(define pal-major                #x162228FF)  ; major grid lines

;; node socket colours (field library palette entries)
(define pal-socket-in            #x009688FF)
(define pal-socket-out           #xF07178FF)
