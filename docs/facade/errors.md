# Results and recovery

Check a Result with its boolean conversion. Read error().code and error().message only on failure. Read value() only after success. Moving a successful factory result transfers ownership. Calling the wrong accessor throws. Some synchronous host conveniences such as a display plan also report exceptions, so catch exceptions at the application boundary.

| ErrorCode | Suggested response |
| --- | --- |
| invalidArgument, invalidState | Correct the request or lifecycle ordering. A pending Operation also reports invalidState from result(). |
| unsupported | Check operation capabilities or optional targets before offering a control. |
| unavailable, noCoverage | Display missing information. Unknown water depth must never imply clearance. |
| offline, network | Use cached data or retry after connectivity returns and policy permits acquisition. |
| storage, insufficientSpace | Check permissions and free space. Preview installation requirements first. |
| agreementRequired | Present the supplied agreement. Set consent only after acceptance. |
| incompatiblePack, corruptData | Retain the active revision, verify media and obtain compatible data. |
| resourceLimit | Drain events, reduce pending work or lower resource use. |
| rendering | Check diagnostics, release borrowed resources and recreate the attachment if required. |
| cancelled | Acknowledge the terminal state and discard obsolete results. |
| internal | Record the message with the build version and operation ID. |

An accepted submission can still fail during execution. On terminal delivery inspect the operation or task result again. Messages from native providers may vary. Make control decisions using the code. A complete query can legitimately have zero matches. Check coverage, suitability, datum, age and completeness independently.
