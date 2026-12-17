# Falcon C++ API {#mainpage}

<div class="for_developers">
<div class="for_developers_text"><b>This reference is for developers</b> who write processors in C++ or work on Falcon's own code. To design and run an experiment, read the documentation.</div>
<div><a class="documentation_button" href="../overview/index.html">Go to the documentation</a></div>
</div>

## Writing a processor

@ref template_processor::Gain "Gain" is a small, complete processor. It lies in [src/processors/custom/template_processor](https://github.com/falcon-neuro/falcon/tree/develop/src/processors/custom/template_processor), a folder to copy for processors of your own. The folder's README gives the steps.

| A processor's part | Types |
|--------------------|-------|
| The form that every processor has | @ref Processor, @ref RegisteredName |
| Samples, as input or output | @ref StreamInfo, @ref SampleHeader, @ref SampleBuffer |
| Events, as input or output | @ref StreamEvent, @ref EventBuffer, @ref ChannelMask |
| State values, as input or output | @ref StateValue |
| An input that takes several connections | @ref Slots, @ref Slot |
| An option that is a file or a folder | @ref FilePath, @ref DirectoryPath |
| A core that no other processor shares | @ref NeedsItsOwnCore |

The built-in processors, such as @ref SpikeDetector and @ref IirFilter, are written in the same form.
