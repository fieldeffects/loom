#|
 | editor/viewport.scm — the voxel viewport node type (one node type per file).
 |
 | Loaded by the host after common.scm, before init.scm. Expects the host to
 | have bound *editor-width* / *editor-height* (window size) and ST_VIEWPORT
 | (the plugin sector type id registered by editor/viewport.h).
 |
 | Convention (see docs/gui.md): <prefix>-width / <prefix>-height /
 | <prefix>-id / <prefix>-anchors + (<prefix>-descriptor) returning the list
 | of sector descriptors; init.scm instantiates it with (load-module "viewport").
 |#

(define viewport-id      (encode-uid mt-viewport 0 pt-node 0))
(define viewport-uid     (encode-uid mt-viewport 0 pt-control 0))
(define viewport-width  *editor-width*)
(define viewport-height *editor-height*)
(define viewport-anchors ANCHOR_ALL)

(define (viewport-descriptor)
  (list
    ;; Node frame — needed by field_resize_field's stencil restamping.
    (sector
      ID:      viewport-id
      Width:   viewport-width
      Height:  viewport-height
      Type:    ST_NODE
      Label:   "VIEWPORT"
      Flags:   0
    )
    ;; The viewport plugin entity — renders the voxel world (editor/viewport.h).
    (sector
      ID:       viewport-uid
      NodeID:   viewport-id
      Left:     0
      Top:      0
      Width:    viewport-width
      Height:   viewport-height
      Type:     ST_VIEWPORT
      CoreType: F_CT_STATIC
      Flags:    0
    )
  ))
