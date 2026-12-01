# Ephys viewer

The part of the UI that shows a run's signals and events. Its code is in `src/ui/signal_viewer/`, hidden since the pipeline designer became the main page (see **The main page is the pipeline designer** in pipeline_designer.md).

## Spec

- **Part of the first product**, beside the pipeline designer (decided by the user on 1 December 2026: "i want ephys viewer as well"; see **Order of work** in beyond_prototype.md).

## Open questions

- **Live or recorded.** A viewer of a running pipeline needs a bridge between the engine program and the UI, through which the UI reads streams and events, and the order of work puts that bridge after the UI (see **Order of work** in beyond_prototype.md). A viewer of a run's recording needs only its files. Raised by the agent on 1 December 2026.
