#|
 | editor/toolbar.scm — the toolbar node type (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to the viewport below.
 |
 | Controls (the C host polls these; see editor/editor.h):
 |   ADD / SUB / PAINT — radio group 1: the active brush
 |   BRUSH  — brush radius slider (world units)
 |   MAT    — brush material id slider
 |   VIEW   — cycles the debug render modes (lit/wire/normals/material/SDF/dirty);
 |            the current mode shows in the dedicated label right of the button
 |            (tb-mode-uid; the host updates it via field_set_text_data)
 |   SAVE/LOAD — write/read the volume as a .manifold asset (loom-save.manifold/)
 |   Terrain generation lives in the dedicated terragen node (terragen.scm).
 |#

(define toolbar-id     #x200)
(define tb-title-uid   #x202)
(define tb-hint-uid    #x203)
(define tb-fps-uid     #x204)
(define tb-add-uid     #x205)
(define tb-sub-uid     #x206)
(define tb-paint-uid   #x207)
(define tb-brush-uid   #x208)
(define tb-brush-label-uid #x209)
(define tb-mat-uid     #x20a)
(define tb-mat-label-uid #x20b)
(define tb-view-uid    #x20c)
(define tb-save-uid    #x20d)
(define tb-load-uid    #x20e)
(define tb-stats-uid   #x20f)
(define tb-add-label-uid  #x210)
(define tb-sub-label-uid  #x211)
(define tb-paint-label-uid #x212)
(define tb-view-cap-uid  #x213)
(define tb-save-cap-uid  #x214)
(define tb-load-cap-uid  #x215)
(define tb-mode-uid      #x216)
(define toolbar-width   640)
(define toolbar-height  100)
(define toolbar-anchors ANCHOR_NONE)

(define (toolbar-descriptor)
  (list
    (sector
      ID:      toolbar-id
      Width:   toolbar-width
      Height:  toolbar-height
      Type:    ST_NODE
      Label:   "TOOLBAR"
      Flags:   0
    )
    (sector
      ID:       tb-title-uid
      NodeID:   toolbar-id
      Left:     10
      Top:      7
      Width:    170
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "LOOM MESH SLICE"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tb-fps-uid
      NodeID:   toolbar-id
      Left:     200
      Top:      7
      Width:    90
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "FPS --"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    ;; Brush mode — radio group 1 (the field core enforces exclusivity).
    (sector
      ID:           tb-add-uid
      NodeID:       toolbar-id
      Left:         330
      Top:          6
      Width:        20
      Height:       20
      Type:         ST_CHECKBOX
      DefaultValue:  1
      RadioID:      1
      CoreType:     F_CT_CONTROL
      Flags:        RADIO
    )
    (sector
      ID:       tb-add-label-uid
      NodeID:   toolbar-id
      Left:     354
      Top:     10
      Width:    44
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "ADD"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tb-sub-uid
      NodeID:       toolbar-id
      Left:         400
      Top:          6
      Width:        20
      Height:       20
      Type:         ST_CHECKBOX
      DefaultValue:  0
      RadioID:      1
      CoreType:     F_CT_CONTROL
      Flags:        RADIO
    )
    (sector
      ID:       tb-sub-label-uid
      NodeID:   toolbar-id
      Left:     424
      Top:     10
      Width:    44
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "SUB"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tb-paint-uid
      NodeID:       toolbar-id
      Left:         470
      Top:          6
      Width:        20
      Height:       20
      Type:         ST_CHECKBOX
      DefaultValue:  0
      RadioID:      1
      CoreType:     F_CT_CONTROL
      Flags:        RADIO
    )
    (sector
      ID:       tb-paint-label-uid
      NodeID:   toolbar-id
      Left:     494
      Top:     10
      Width:    60
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "PAINT"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tb-hint-uid
      NodeID:   toolbar-id
      Left:     10
      Top:      32
      Width:    620
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "LMB BRUSH(Z-LOCK)/RMB CARVE/ALT+LMB ROT/SHIFT+LMB ZOOM/MMB PAN/WHEEL SDF-Z/ESC"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tb-brush-label-uid
      NodeID:   toolbar-id
      Left:     10
      Top:     58
      Width:    58
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "BRUSH"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tb-brush-uid
      NodeID:       toolbar-id
      Left:         72
      Top:          56
      Width:        120
      Height:       20
      Type:         ST_SLIDER
      SubType:      SS_A
      DefaultValue:  2.5
      RangeMin:     0.5
      RangeMax:     8.0
      StepCoarse:   0.25
      StepFine:     0.05
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:       tb-mat-label-uid
      NodeID:   toolbar-id
      Left:     210
      Top:     58
      Width:    40
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "MAT"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tb-mat-uid
      NodeID:       toolbar-id
      Left:         252
      Top:          56
      Width:        70
      Height:       20
      Type:         ST_SLIDER
      SubType:      SS_A
      DefaultValue:  1
      RangeMin:     1
      RangeMax:     6
      StepCoarse:   1
      StepFine:     0
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:           tb-view-uid
      NodeID:       toolbar-id
      Left:         330
      Top:          56
      Width:        60
      Height:       20
      Type:         ST_MOMENTARY
      Label:        "VIEW"
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:           tb-save-uid
      NodeID:       toolbar-id
      Left:         474
      Top:          56
      Width:        70
      Height:       20
      Type:         ST_MOMENTARY
      Label:        "SAVE"
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:           tb-load-uid
      NodeID:       toolbar-id
      Left:         550
      Top:          56
      Width:        70
      Height:       20
      Type:         ST_MOMENTARY
      Label:        "LOAD"
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    ;; Button captions — ST_MOMENTARY/ST_CHECKBOX draw only the box, never
    ;; the Label, so the caption is a TRANSPARENT textbox laid OVER the
    ;; button: its text lands on TL (composited after FG, so it shows on
    ;; top of the button) and TRANSPARENT keeps hit-testing on the button.
    (sector
      ID:       tb-view-cap-uid
      NodeID:   toolbar-id
      Left:     338
      Top:      56
      Width:    44
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "VIEW"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tb-save-cap-uid
      NodeID:   toolbar-id
      Left:     482
      Top:      56
      Width:    54
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "SAVE"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tb-load-cap-uid
      NodeID:   toolbar-id
      Left:     558
      Top:      56
      Width:    54
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "LOAD"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    ;; Current debug view — the host updates it via field_set_text_data
    ;; every time the VIEW button cycles (editor-view-uid -> mode names).
    (sector
      ID:       tb-mode-uid
      NodeID:   toolbar-id
      Left:     396
      Top:      58
      Width:    74
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "LIT"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    ;; Per-frame stats line (the host sets it via field_set_text_data).
    (sector
      ID:       tb-stats-uid
      NodeID:   toolbar-id
      Left:     10
      Top:      78
      Width:    620
      Height:   18
      Type:     ST_TEXTBOX
      Label:    ""
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
  ))
