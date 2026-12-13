#|
 | editor/common.scm — shared s7 helpers for GUI layout scripts.
 |
 | Loaded by the host (editor/editor.h) before any node-type script and before
 | editor/init.scm. Same helpers as old loom's modules/init.scm: the `sector`
 | macro turns keyword arguments into a positional (create-sector-descriptor …)
 | call (bound by field/field_s7.h).
 |
 | Node-type scripts (viewport.scm, toolbar.scm, …) and the layout entry
 | (init.scm) rely on these being defined. See docs/gui.md.
 |#

;;--------------------------------------------------------------------------
;; UID encoding: 32-bit identifier [ AA BB CC DD ]
;;   AA : module/node type, BB : id/position, CC : parameter type, DD : param id
;;--------------------------------------------------------------------------

(define (encode-uid mt mp pt pp)
  (logior (ash mt 24)
          (ash mp 16)
          (ash pt 8)
          pp))

(define (decode-uid data)
  (list (logand #xff (ash data -24))  ; mt
        (logand #xff (ash data -16))  ; mp
        (logand #xff (ash data -8))   ; pt
        (logand #xff data)))          ; pp

;;--------------------------------------------------------------------------
;; Small utilities.
;;--------------------------------------------------------------------------

(define (control-counter initial)
  (let ((n initial))
    (lambda ()
      (let ((val n))
        (set! n (+ n 1))
        val))))

(define (partition-keywords args)
    (let loop ((lst args) (acc '()))
        (if (null? lst)
            (reverse acc)
            (loop (cddr lst)
                (cons (cons (car lst) (cadr lst)) acc)))))

(define (merge-defaults defaults pairs)
    (map (lambda (d)
        (let ((found (assq (car d) pairs)))
            (if found (cdr found) (cdr d))))
            defaults))

;;--------------------------------------------------------------------------
;; (sector Key: value …) -> (create-sector-descriptor …) with defaults.
;; Argument order is fixed positionally and must match s7_sector_descriptor
;; in field/field_s7.h: id node_id l t w h type subtype default min max
;; step_coarse step_fine radio_id label flags callback_target core_type
;; aux_x aux_y callback_event.
;;--------------------------------------------------------------------------

(define-macro (sector . args)
    (let* ((pairs (partition-keywords args))
        (defaults '((ID:                . -1)
                    (NodeID:            . 0)
                    (Left:              . 0)
                    (Top:               . 0)
                    (Width:             . 10)
                    (Height:            . 10)
                    (Type:              . 0)
                    (SubType:           . 0)
                    (DefaultValue:      . 0.0)
                    (RangeMin:          . 0.0)
                    (RangeMax:          . 100.0)
                    (StepCoarse:        . 1.0)
                    (StepFine:          . 0.1)
                    (RadioID:           . 0)
                    (Label:             . "")
                    (Flags:             . 0)
                    (CallbackTarget:    . 0)
                    (CoreType:          . 0)
                    (AuxX:              . 0)
                    (AuxY:              . 0)
                    (CallbackEvent:     . 0)
                )
            )
         )
    `(create-sector-descriptor ,@(merge-defaults defaults pairs))))
