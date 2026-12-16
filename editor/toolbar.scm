#|
 | editor/toolbar.scm — the toolbar node type (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm.
 | Textboxes are TRANSPARENT so clicks pass through to the viewport below.
 |#

(define toolbar-id     #x200)
(define tb-title-uid   #x202)
(define tb-hint-uid    #x203)
(define tb-fps-uid     #x204)
(define tb-splat-uid   #x205)
(define tb-splat-label-uid #x206)
(define tb-blur-uid        #x207)
(define tb-blur-label-uid   #x208)
(define toolbar-width   560)
(define toolbar-height  80)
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
      Label:    "LOOM EDITOR"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:       tb-hint-uid
      NodeID:   toolbar-id
      Left:     10
      Top:      32
      Width:    540
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "LMB ADD / RMB DELETE / ALT+LMB ROTATE / SHIFT+LMB ZOOM / MMB PAN"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    ;; FPS readout — the host updates it via (set-text editor-fps-uid …) or
    ;; field_set_text_data on the handle it read back.
    (sector
      ID:       tb-fps-uid
      NodeID:   toolbar-id
      Left:     210
      Top:      7
      Width:    100
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "FPS --"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    ;; Render-option checkbox: render the voxel world as a cloud of soft 3-D
    ;; Gaussians instead of hard voxel faces (editor/splat.h). The host polls
    ;; value[CP_COARSE] of this entity (published as editor-splat-uid).
    (sector
      ID:           tb-splat-uid
      NodeID:       toolbar-id
      Left:         330
      Top:          6
      Width:        20
      Height:       20
      Type:         ST_CHECKBOX
      DefaultValue: 0
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
    (sector
      ID:       tb-splat-label-uid
      NodeID:   toolbar-id
      Left:     354
      Top:      10
      Width:    190
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "GAUSSIAN SPLATS"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    ;; Splat blur slider — multiplier on the splat semi-axes (editor/splat.h
    ;; applies it at projection time, so no chunk rebuild is needed). The host
    ;; polls value[CP_COARSE] of this entity (published as editor-blur-uid).
    (sector
      ID:       tb-blur-label-uid
      NodeID:   toolbar-id
      Left:     10
      Top:      58
      Width:    44
      Height:   20
      Type:     ST_TEXTBOX
      Label:    "BLUR"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
    (sector
      ID:           tb-blur-uid
      NodeID:       toolbar-id
      Left:         56
      Top:          56
      Width:        180
      Height:       20
      Type:         ST_SLIDER
      SubType:      SS_A
      DefaultValue: 1.0
      RangeMin:     0.25
      RangeMax:     4.0
      StepCoarse:   0.05
      StepFine:     0.01
      CoreType:     F_CT_CONTROL
      Flags:        0
    )
  ))
