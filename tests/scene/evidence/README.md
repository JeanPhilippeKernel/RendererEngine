# Scene runtime evidence

These files retain scene-runtime and Play observations. The
[M2 profile candidate](../../../docs/design/future-plan/scene-runtime-m2-profile-candidate.md)
indexes the M2 evidence. Each archive describes its own run and does not qualify
the current build or a production profile.

- [capacity](capacity/) contains synthetic workload, draw-limit and texture
  admission observations.
- [failures](failures/) contains package-failure observations.
- [lifecycle](lifecycle/) contains cancellation, replacement and soak evidence.
- [performance](performance/) contains timing traces and presentation diagnostics.
  The [M3 Play calibration](performance/m3-play-macos-calibration-20261202.tar.gz)
  records fixed-window same-process samples and separately identifies earlier
  fresh-process samples with mixed window geometry.
  The [fixed-window calibration](performance/m3-play-fixed-macos-calibration-20261202.tar.gz)
  includes 30 fresh-process and 30 same-process Play entries per fixture, plus
  the rejected and replacement attempts.
  The [GPU-completion calibration](performance/m3-play-gpu-completion-macos-20261202.tar.gz)
  records 30 fresh-process and 30 same-process visible Play entries per fixture
  on a later runner. Timeline polling gives a completion upper bound and does
  not establish presentation or satisfy the remaining qualification gates.
  The [current-runner hitch trace](performance/m3-play-hitch-macos-20261202.tar.gz)
  retains a failed conservative main-thread check and diagnostic attribution;
  it does not close the frame-stall gate.
- [visual](visual/) contains SampleProject capture and semantic-control evidence.

The reviewed reference images remain in `ZEngine/tests/Rendering/Fixtures`;
M2 performance and calibrated-resource qualification is tracked in
[follow-up #880](https://github.com/JeanPhilippeKernel/RendererEngine/issues/880).
M3 retains the qualification gates in [Editor Play Mode](../../../docs/design/future-plan/editor-play-mode.md).
