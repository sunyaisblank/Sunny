%% Record what LilyPond itself engraves, for test_lilypond_engraving.py.
%%
%% -dinclude-settings reads this file before the untouched export. One Score
%% engraver sees every grob, and writes one tab-separated line for each kind
%% the test asks about once the bounds of all spanners are settled:
%% name, staff, voice, start, start grace, end, end grace, details.

\version "2.24.0"

#(define (listener-moment grob)
   ;; The musical time of the column that carries an item.
   (let loop ((grob grob))
     (if (ly:grob? grob)
         (let ((when (ly:grob-property grob 'when #f)))
           (if (ly:moment? when) when (loop (ly:grob-parent grob X))))
         #f)))

#(define (listener-pitch pitch)
   (format #f "~a:~a:~a"
           (modulo (ly:pitch-notename pitch) 7)
           (* 2 (ly:pitch-alteration pitch))
           (+ 4 (ly:pitch-octave pitch))))

#(define (listener-head-pitch grob)
   (let ((cause (event-cause grob)))
     (if (and cause (ly:pitch? (ly:event-property cause 'pitch)))
         (listener-pitch (ly:event-property cause 'pitch))
         "-")))

#(define (listener-pitches grob)
   ;; The pitches an attachment point stands for: a head, or a whole column.
   (if (not (ly:grob? grob))
       "-"
       (let ((heads (ly:grob-object grob 'note-heads #f)))
         (if heads
             (string-join
              (sort (map listener-head-pitch (ly:grob-array->list heads)) string<?) ",")
             (listener-head-pitch grob)))))

#(define (listener-text grob)
   (let ((text (ly:grob-property grob 'text)))
     (if (markup? text) (markup->string text) "-")))

#(define (listener-event grob property)
   (let ((cause (event-cause grob)))
     (if cause (ly:event-property cause property) "-")))

#(define (listener-duration grob)
   (let ((duration (listener-event grob 'duration)))
     (if (ly:duration? duration)
         (format #f "~a ~a ~a"
                 (ly:moment-main (ly:duration-length duration))
                 (ly:duration-log duration)
                 (ly:duration-dot-count duration))
         "- - -")))

#(define (listener-bounds grob)
   (format #f "~a ~a"
           (listener-pitches (ly:spanner-bound grob LEFT))
           (listener-pitches (ly:spanner-bound grob RIGHT))))

#(define (listener-parent grob)
   ;; What a mark belongs to: one head inside a chord, otherwise the column.
   (let* ((parents (list (ly:grob-parent grob X) (ly:grob-parent grob Y)))
          (heads (filter (lambda (parent)
                           (and (ly:grob? parent) (eq? (grob::name parent) 'NoteHead)))
                         parents)))
     (listener-pitches (if (pair? heads) (first heads) (first parents)))))

#(define listener-details
   `((NoteHead . ,(lambda (grob)
                    (format #f "~a ~a ~a ~a"
                            (listener-head-pitch grob)
                            (listener-duration grob)
                            (ly:grob-property grob 'style 'default)
                            (ly:grob-property grob 'font-size 0))))
     (Rest . ,listener-duration)
     (MultiMeasureRest . ,(const ""))
     (Flag . ,(lambda (grob) (format #f "~a" (ly:grob-property grob 'stroke-style "-"))))
     (Tie . ,listener-bounds)
     (Slur . ,listener-bounds)
     (Glissando . ,listener-bounds)
     (Beam . ,(const ""))
     (TupletBracket . ,(lambda (grob)
                         (format #f "~a/~a"
                                 (listener-event grob 'denominator)
                                 (listener-event grob 'numerator))))
     (Hairpin . ,(lambda (grob) (format #f "~a" (ly:grob-property grob 'grow-direction))))
     (DynamicText . ,listener-text)
     (Script . ,(lambda (grob)
                  (format #f "~a ~a"
                          (listener-event grob 'articulation-type)
                          (listener-parent grob))))
     (BreathingSign . ,(lambda (grob) (format #f "~a" (first (listener-event grob 'class)))))
     (Fingering . ,(lambda (grob)
                     (format #f "~a ~a" (listener-text grob) (listener-parent grob))))
     (StringNumber . ,(lambda (grob)
                        (format #f "~a ~a"
                                (listener-event grob 'string-number)
                                (listener-parent grob))))
     (TextScript . ,listener-text)
     (BendAfter . ,(lambda (grob)
                     (format #f "~a ~a"
                             (inexact->exact (ly:grob-property grob 'delta-position))
                             (listener-pitches (ly:spanner-bound grob LEFT)))))
     (Arpeggio . ,(lambda (grob) (format #f "~a" (ly:grob-property grob 'arpeggio-direction 0))))
     (OttavaBracket . ,listener-text)
     (SustainPedal . ,listener-text)
     (Clef . ,(lambda (grob)
                (format #f "~a ~a"
                        (ly:grob-property grob 'glyph)
                        (ly:grob-property grob 'staff-position))))
     (KeySignature . ,(lambda (grob)
                        (string-join
                         (sort (map (lambda (entry)
                                      (format #f "~a:~a" (car entry) (* 2 (cdr entry))))
                                    (ly:grob-property grob 'alteration-alist))
                               string<?)
                         ",")))
     (TimeSignature . ,(lambda (grob)
                         (let ((fraction (ly:grob-property grob 'fraction)))
                           (format #f "~a/~a" (car fraction) (cdr fraction)))))
     (BarLine . ,(lambda (grob) (format #f "~a" (ly:grob-property grob 'glyph))))
     (MetronomeMark . ,(lambda (grob)
                         (let ((unit (listener-event grob 'tempo-unit))
                               (text (listener-event grob 'text)))
                           (format #f "~a ~a ~a"
                                   (if (ly:duration? unit)
                                       (ly:moment-main (ly:duration-length unit))
                                       "-")
                                   (listener-event grob 'metronome-count)
                                   (if (markup? text) (markup->string text) "")))))
     (RehearsalMark . ,listener-text)
     (LyricText . ,listener-text)
     (StanzaNumber . ,listener-text)
     (LyricHyphen . ,(const ""))
     (LyricExtender . ,(const ""))))

#(define (listener-when moment)
   (if moment
       (format #f "~a\t~a" (ly:moment-main moment) (ly:moment-grace moment))
       "-\t-"))

#(define (Listener_engraver context)
   (let ((grobs '())
         (staves '())
         (lyrics '()))
     (define (index-of item items)
       (let ((tail (memq item items))) (if tail (1- (length tail)) "-")))
     (make-engraver
      (acknowledgers
       ((grob-interface engraver grob source)
        (let* ((owner (ly:translator-context source))
               (staff (ly:context-find owner 'Staff))
               (name (grob::name grob)))
          (if (and (eq? name 'StaffSymbol) (not (memq staff staves)))
              (set! staves (cons staff staves)))
          (if (and (eq? (ly:context-name owner) 'Lyrics) (not (memq owner lyrics)))
              (set! lyrics (cons owner lyrics)))
          (if (and (assq name listener-details)
                   (not (eq? (ly:context-name owner) 'NullVoice)))
              (set! grobs (cons (list grob name owner staff) grobs))))))
      ((finalize engraver)
       (let ((port (open-output-file "engraved.tsv")))
         (set-port-encoding! port "UTF-8")
         (for-each
          (lambda (entry)
            (let* ((grob (first entry))
                   (name (second entry))
                   (owner (third entry))
                   (spanner (ly:spanner? grob)))
              (if (grob::is-live? grob)
                  (format port "~a\t~a\t~a\t~a\t~a\t~a\n"
                          name
                          (index-of (fourth entry) staves)
                          (if (eq? (ly:context-name owner) 'Lyrics)
                              (index-of owner lyrics)
                              (ly:context-id owner))
                          (listener-when
                           (listener-moment (if spanner (ly:spanner-bound grob LEFT) grob)))
                          (listener-when
                           (listener-moment (if spanner (ly:spanner-bound grob RIGHT) grob)))
                          ((assq-ref listener-details name) grob)))))
          (reverse grobs))
         (close-port port))))))

#(define (listener-drawn grob)
   ;; A glissando between close heads can be engraved with no visible line.
   (let ((port (open-file "drawn.tsv" "a")))
     (format port "~a\n" (interval-length (ly:grob-extent grob (ly:grob-common-refpoint
                                                                (ly:spanner-bound grob LEFT)
                                                                (ly:spanner-bound grob RIGHT)
                                                                X)
                                                          X)))
     (close-port port)))

\layout {
  \context {
    \Score
    \consists #Listener_engraver
    \override Glissando.after-line-breaking = #listener-drawn
  }
}
