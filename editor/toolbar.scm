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
(define toolbar-width   560)
(define toolbar-height  56)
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
      Label:    "LMB add / RMB delete / ALT+LMB rotate / SHIFT+LMB zoom / MMB pan"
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
      Label:    "gaussian splats"
      CoreType: F_CT_STATIC
      Flags:    TRANSPARENT
    )
  ))
