# SAT model verification report

* Oracle: `independent-clause-evaluator`; the solver's status line is echoed, never trusted.
* Fixed samples: `crossline`, `multi`, `unsat`, `unused`.

## Gates

| Gate | Passed | Checks |
| --- | --- | --- |
| `functional_correctness_and_compatibility` | yes | 19 |
| `state_lifecycle` | yes | 15 |

## Cases

| Case | Result | Detail |
| --- | --- | --- |
| `crossline` | PASS | verdict=VERIFIED submittable=True |
| `crossline-oracle` | PASS | independent re-evaluation falsified [] |
| `unused` | PASS | verdict=VERIFIED submittable=True |
| `unused-oracle` | PASS | independent re-evaluation falsified [] |
| `multi` | PASS | verdict=VERIFIED submittable=True |
| `multi-oracle` | PASS | independent re-evaluation falsified [] |
| `unsat` | PASS | verdict=NOT_APPLICABLE submittable=False |
| `crossline-solver` | PASS | solver status/witness unchanged: True |
| `unused-solver` | PASS | solver status/witness unchanged: True |
| `multi-solver` | PASS | solver status/witness unchanged: True |
| `unsat-solver` | PASS | solver status/witness unchanged: True |
| `crossline-wrap` | PASS | assignment spans 2 'v' lines |
| `unused-vars` | PASS | declared=8 unused=[4, 5, 6, 7, 8] assigned=8 |
| `unused-omitted` | PASS | verdict=VERIFIED submittable=True |
| `unused-partial` | PASS | verdict=VERIFIED submittable=True |
| `multi-a` | PASS | verdict=VERIFIED submittable=True |
| `multi-b` | PASS | verdict=VERIFIED submittable=True |
| `multi-c` | PASS | verdict=VERIFIED submittable=True |
| `unsat-bogus` | PASS | verdict=REJECTED submittable=False |
| `bad-model` | PASS | verdict=REJECTED submittable=False |
| `bad-model-no-partial` | PASS | rejected report exposes no model |
| `partial-model` | PASS | verdict=REJECTED submittable=False |
| `conflicting-model` | PASS | verdict=REJECTED submittable=False |
| `truncated-model` | PASS | verdict=REJECTED submittable=False |
| `out-of-range` | PASS | verdict=REJECTED submittable=False |
| `garbage-token` | PASS | verdict=REJECTED submittable=False |
| `tabs-accepted` | PASS | verdict=VERIFIED submittable=True |
| `trailing-literals` | PASS | verdict=REJECTED submittable=False |
| `double-terminator` | PASS | verdict=REJECTED submittable=False |
| `no-witness` | PASS | verdict=REJECTED submittable=False |
| `falsified-clause` | PASS | verdict=REJECTED submittable=False |
| `bad-formula` | PASS | verdict=REJECTED submittable=False |
| `retry-after-reject` | PASS | verdict=VERIFIED submittable=True |
| `retry-independent` | PASS | corrected model verified and submittable |

Overall: **PASS**
