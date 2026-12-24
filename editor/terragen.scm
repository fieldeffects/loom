#|
 | editor/terragen.scm — the terrain generator node type (one node per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to whatever is below.
 |
 | Controls (the C host polls these; see editor/editor.h):
 |   MAX H    — max terrain height slider (cells; terrain spans ~2..MAX H)
 |   FEATURE  — noise feature size slider (cells; bigger = broader hills)
 |   SEED     — deterministic PRNG seed (same seed -> identical terrain)
 |   ROCKS    — number of boulders scattered on the surface
 |   The whole terrain is ONE uniform material — the toolbar's MAT slider
 |   (read at GENERATE time), no per-elevation banding.
 |   GENERATE — clear the volume and generate terrain from the parameters
 |   CLEAR    — clear the volume (back to the empty grid)
 |#

(define terragen-id     #x300)
(define tg-title-uid   #x302)
(define tg-maxh-uid    #x303)
(define tg-maxh-label-uid   #x304)
(define tg-feature-uid #x305)
(define tg-feature-label-uid #x306)
(define tg-seed-uid    #x307)
(define tg-seed-label-uid   #x308)
(define tg-rocks-uid   #x309)
(define tg-rocks-label-uid #x30a)
(define tg-gen-uid     #x30b)
(define tg-gen-cap-uid #x30c)
(define tg-clear-uid   #x30d)
(define tg-clear-cap-uid #x30e)
(define terragen-width  250)
(define terragen-height 160)
(define terragen-anchors ANCHOR_NONE)

(define (terragen-descriptor)
  (list
    (sector
      ID:      terragen-id
      Width:   terragen-width
      Height:  terragen-height
      Type:    ST_NODE
      Label:   "TERRAGEN"
      Flags:   0
    )
    (sector
      ID:       tg-title-uid
      NodeID:   terragen-id
      Left:     10
      Top:      6
      Width:    160
      Height:   18
      Type:     ST_TEXTBOX
      Label:    "TERRAIN GEN"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tg-maxh-label-uid
      NodeID:   terragen-id
      Left:     10
      Top:      32
      Width:    64
      Height:   18
      Type:     ST_TEXTBOX
      Label:    "MAX H"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tg-maxh-uid
      NodeID:       terragen-id
      Left:         78
      Top:          30
      Width:        160
      Height:       20
      Type:         ST_SLIDER
      SubType:      SS_A
      DefaultValue: 24
      RangeMin:     4
      RangeMax:     40
      StepCoarse:   1
      StepFine:     0.1
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:       tg-feature-label-uid
      NodeID:   terragen-id
      Left:     10
      Top:      56
      Width:    64
      Height:   18
      Type:     ST_TEXTBOX
      Label:    "FEATURE"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tg-feature-uid
      NodeID:       terragen-id
      Left:         78
      Top:          54
      Width:        160
      Height:       20
      Type:         ST_SLIDER
      SubType:      SS_A
      DefaultValue: 18
      RangeMin:     8
      RangeMax:     48
      StepCoarse:   1
      StepFine:     0.5
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:       tg-seed-label-uid
      NodeID:   terragen-id
      Left:     10
      Top:      80
      Width:    64
      Height:   18
      Type:     ST_TEXTBOX
      Label:    "SEED"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tg-seed-uid
      NodeID:       terragen-id
      Left:         78
      Top:          78
      Width:        160
      Height:       20
      Type:         ST_SLIDER
      SubType:      SS_A
      DefaultValue: 20260101
      RangeMin:     1
      RangeMax:     9999999
      StepCoarse:   1
      StepFine:     0
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:       tg-rocks-label-uid
      NodeID:   terragen-id
      Left:     10
      Top:      104
      Width:    64
      Height:   18
      Type:     ST_TEXTBOX
      Label:    "ROCKS"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tg-rocks-uid
      NodeID:       terragen-id
      Left:         78
      Top:          102
      Width:        160
      Height:       20
      Type:         ST_SLIDER
      SubType:      SS_A
      DefaultValue: 20
      RangeMin:     0
      RangeMax:     60
      StepCoarse:   1
      StepFine:     0
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    ;; GENERATE — clear + procedurally generate terrain from the sliders.
    (sector
      ID:           tg-gen-uid
      NodeID:       terragen-id
      Left:         10
      Top:          130
      Width:        112
      Height:       22
      Type:         ST_MOMENTARY
      Label:        "GENERATE"
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:           tg-clear-uid
      NodeID:       terragen-id
      Left:         130
      Top:          130
      Width:        108
      Height:       22
      Type:         ST_MOMENTARY
      Label:        "CLEAR"
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    ;; Button captions — ST_MOMENTARY draws only the box, never the Label, so
    ;; the caption is a TRANSPARENT textbox laid OVER the button (same
    ;; pattern as the toolbar's VIEW/SAVE/LOAD).
    (sector
      ID:       tg-gen-cap-uid
      NodeID:   terragen-id
      Left:     18
      Top:      130
      Width:    96
      Height:   22
      Type:     ST_TEXTBOX
      Label:    "GENERATE"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tg-clear-cap-uid
      NodeID:   terragen-id
      Left:     138
      Top:      130
      Width:    54
      Height:   22
      Type:     ST_TEXTBOX
      Label:    "CLEAR"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
  ))
