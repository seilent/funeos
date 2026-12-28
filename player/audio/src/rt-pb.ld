SECTIONS
{
    .rtsetup :
    {
        */fa/output.o(.text.*thread_setup*)
    }
    .rt : ALIGN(4096)
    {
        __rt_start = .;
        */fa/output.o(.text .text.* .rodata .rodata.*)
        */fa/namedsink.o(.text .text.* .rodata .rodata.*)
        */fa/resample.o(.text .text.* .rodata .rodata.*)
        */fa/ratestage.o(.text .text.* .rodata .rodata.*)
        */fa/pipesink.o(.text._ZNK2fa8PipeSink4linkEv* .text._ZNK2fa8PipeSink6fadingEv* .text._ZN2fa8PipeSink6set_eqE*
                        .text._ZN2fa8PipeSink8prime_eqE* .text._ZN2fa8PipeSink6run_eqE*)
        */fa/eq.o(.text._ZN2fa6eq_run* .text._ZN2fa8gain_run* .text._ZN2fa9gain_ramp* .text._ZN2fa6eq_row* .text._ZN2fa8eq_reset*
                  .text._ZN2faL10direct_run* .text._ZN2faL9delta_run* .text.fa_eqs .rodata .rodata.*)
        */fa/eq.o(.text._ZN2fa9eq_listed* .text._ZN2fa9eq_design* .text._ZN2faL9build_row*
                  .text._ZN2faL14identity_pairs* .text._ZN2faL7cancels* .text._ZN2fa13design_biquad*
                  .text._ZN2fa15quantize_biquad* .text._ZN2fa17dequantize_biquad* .text._ZN2faL2qv*
                  .text._ZN2faL3mag* .text._ZN2faL4mag2* .text._ZN2faL10curve_mag2* .text._ZN2faL9direct_ok*
                  .text._ZN2faL11direct_near* .text._ZZN2faL11direct_near* .text._ZN2fa7db_to_q*
                  .text._ZN2fa9eq_budget* .text._ZN2fa8eq_fixed*)
        */fa/engine.o(.text._ZN2fa6WakerT*)
        *(.text*._ZNK2fa4Sink3dacEv .text*._ZNK2fa4Sink8next_dacEv .text*._ZNK2fa4Sink6brokenEv .text*._ZNK2fa4Sink7own_dacEv
          .text*._ZNK2fa4Sink7droppedEv .text*._ZNK2fa4Sink3lpaEv .text*._ZNK2fa4Sink11native_rateERKNS_9PcmFormatE
          .text*._ZN2fa4Sink9bind_quitEPKSt6atomicIbE .text*._ZNK2fa4Sink10open_waitsEv .text*._ZNK2fa4Sink9node_freeEv
          .text*._ZNK2fa4Sink6eq_dacEv)
        */fa/xfeed.o(.text._ZN2fa9xfeed_run* .text._ZN2fa11xfeed_reset* .text._ZN2fa10xfeed_step*)
        *(.text*._ZN2fa4Sink10down_ratioERKNS_9PcmFormatEj)
        *(.text*._ZN2fa4Sink10set_filterEPKNS_9FilterRowE)
        *(.text*._ZNK2fa8PcmRingT*10peak_ahead* .text*._ZN2fa9Resampler8servo_atEj)
        *(.text*._ZNK2fa4Sink12stream_stateEv .text*._ZNK2fa4Sink10last_errnoEv .text*._ZNK2fa4Sink9card_goneEv)
        *(.text*._ZN2fa4Sink12deep_wait_nsE*)
        *(.text*._ZNK2fa4Sink4tailEv .text*._ZN2fa4Sink9push_tailEv)
        *(.text*._ZNK2fa4Sink8out_rateERKNS_9PcmFormatE)
        *(.text*._ZN2fa4Sink4stopEv)
        *(.text*._ZN2fd3Md55blockEPKh* .text*._ZN2fd3Md56updateEPKv* .text*._ZN2fd3Md56digestEPh* .rodata*._ZN2fd3Md55kSineE*)
        */fa/width.o(.text._ZN2fa9width_run* .text._ZN2fa10width_coef* .text._ZN2fa13width_between* .text._ZN2fa10width_step*)
        */fa/tube.o(.text .text.* .rodata .rodata.*)
        *libgcc.a:_divdc3.o(.text)
        *libgcc.a:_muldc3.o(.text)
        *libgcc.a:addtf3.o(.text)
        *libgcc.a:eqtf2.o(.text)
        *libgcc.a:extenddftf2.o(.text)
        *libgcc.a:fixtfsi.o(.text)
        *libgcc.a:fixunstfsi.o(.text)
        *libgcc.a:floatsitf.o(.text)
        *libgcc.a:floatunsitf.o(.text)
        *libgcc.a:multf3.o(.text)
        *libgcc.a:sfp-exceptions.o(.text)
        *libgcc.a:subtf3.o(.text)
        . = ALIGN(4096);
        __rt_end = .;
    }
    .saverstart : ALIGN(4096)
    {
        __saverstart_start = .;
        *(.saverstart.*)
        *(.text*._ZN2fd10ground_runINS_4R565ENS_4RowsEEE*)
        *(.text*._ZN2fd7copy_pxEPtPKti*)
        *(.text*._ZN2fd7copy_pxEPjPKji*)
        *(.text*._ZN2fd8Blend5654spanEPtPKti*)
        *(.text*._ZNK2fd8Blend5654pairEj*)
        *(.text*._ZN2fd7pack565Ej*)
        *(.text*._ZN2fd9unpack565Et*)
        *(.text*._ZN2fd12_GLOBAL__N_18MaskedPxINS_4R565EE4edgeEtti*)
        *(.text*._ZN2fd4prof5leaveEv*)
        *(.text*._ZN2fd4prof8flt_markEv*)
        *(.text*._ZN2fd14ink_groups_rowERNS_9InkGroupsEi*)
        *(.text*._ZN2fd12_GLOBAL__N_18MaskedPxINS_4R565EEC2EjibjPNS0_7BaseTabE*)
        *(.text*._ZN2fd12_GLOBAL__N_1L8base_tabERNS0_7BaseTabEjj*)
        *(.text*._ZN2fd12_GLOBAL__N_1L10ink_groupsItEEiPKT_PKhS2_iiiPi*)
        *(.text*._ZN2fd12_GLOBAL__N_1L11over_groundEttiji*)
        *(.text*._ZN2fd12over_ground5Ettiti*)
        *(.text*._ZN2fd8blend565Etti*)
        . = ALIGN(4096);
        __saverstart_end = .;
    }
}
INSERT BEFORE .text;
SECTIONS
{
    .nolock : ALIGN(4096)
    {
        __nolock_start = .;
        */demac/decoder.o(.bss.filterbuf*)
        *(.bss._ZN2fd5crash7g_pathsE)
        . = ALIGN(4096);
        __nolock_end = .;
    }
}
INSERT AFTER .bss;
