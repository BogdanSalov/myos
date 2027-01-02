/* Properties that change nothing here: pages ask for them (@supports,
 * CSS.supports) and read them back, so their values are checked and kept.
 * They stay out of css_style_t; css_styler_kept() looks for the winning
 * declaration when somebody asks. Also the normal form of values, as browsers
 * write them. Interface: css.h. */
#include "css.h"
#include "values.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* syntax: how many values at most, "," lists and "/" between them, "-" may be
 * negative, then types: l length, p percentage, n number, i integer, c color,
 * s string, d name, D --name, u url, a angle, t time; behind "+" only together
 * with others. Then words; "+" the same, "(" functions. flags: 1 inherited,
 * 2 among the computed ones. In the order of strcmp(). */
typedef struct { const char *name,*initial,*syntax; int flags; } kept_t;
static const kept_t kept[]={
    {"-webkit-border-horizontal-spacing","0px","1l",3},
    {"-webkit-border-vertical-spacing","0px","1l",3},
    {"-webkit-box-align","stretch","1|start|end|center|stretch|baseline",2},
    {"-webkit-box-direction","normal","1|normal|reverse",2},
    {"-webkit-box-flex","0","1ni",2},
    {"-webkit-box-ordinal-group","1","1i",2},
    {"-webkit-box-pack","start","1|start|end|center|justify",2},
    {"-webkit-box-reflect","none","3+lp|left|right|above|below",2},
    {"-webkit-font-smoothing","auto","1|auto|none|antialiased|subpixel-antialiased",3},
    {"-webkit-line-break","auto","1|normal|auto|loose|strict",3},
    {"-webkit-locale","auto","1s|auto",3},
    {"-webkit-mask-box-image","none","4/pniu|stretch|none|round|repeat|+fill|linear-gradient(",2},
    {"-webkit-mask-box-image-outset","0","4lni",2},
    {"-webkit-mask-box-image-repeat","stretch","2|stretch|round|repeat",2},
    {"-webkit-mask-box-image-slice","0 fill","4pni|+fill",2},
    {"-webkit-mask-box-image-source","none","1u|none|linear-gradient(",2},
    {"-webkit-mask-box-image-width","auto","4lpni|auto",2},
    {"-webkit-mask-clip","border-box","1,|text|content-box|border-box|padding-box|content",0},
    {"-webkit-mask-composite","add","1,|plus-lighter|copy|clear|source-over|source-in|source-out|source-atop|destination-over|xor",0},
    {"-webkit-mask-origin","border-box","1,|content-box|border-box|padding-box|content",0},
    {"-webkit-mask-position-x","0%","2,-lp|center|left|right",2},
    {"-webkit-mask-position-y","0%","2,-lp|center|top|bottom",2},
    {"-webkit-perspective-origin-x","","1-lp|center|left|right",0},
    {"-webkit-perspective-origin-y","","1-lp|center|top|bottom",0},
    {"-webkit-rtl-ordering","logical","1|logical|visual",3},
    {"-webkit-ruby-position","before","1|before|after",3},
    {"-webkit-tap-highlight-color","rgba(0, 0, 0, 0.18)","1c",3},
    {"-webkit-text-combine","none","1|none|horizontal",3},
    {"-webkit-text-decorations-in-effect","none","1|none",2},
    {"-webkit-text-orientation","vertical-right","1|upright|sideways|sideways-right",3},
    {"-webkit-text-security","none","1|none|disc|circle|square",3},
    {"-webkit-transform-origin-x","","1-lp|center|left|right",0},
    {"-webkit-transform-origin-y","","1-lp|center|top|bottom",0},
    {"-webkit-transform-origin-z","","1-l",0},
    {"-webkit-user-drag","auto","1|auto|none|element",2},
    {"-webkit-user-modify","read-only","1|read-write|read-only|read-write-plaintext-only",3},
    {"alignment-baseline","auto","1|baseline|auto|middle|central|hanging|text-before-edge|text-after-edge|mathematical|alphabetic|ideographic|before-edge|after-edge",2},
    {"anchor-name","none","1,D|none",2},
    {"anchor-scope","none","1,D|none|all",2},
    {"animation-composition","replace","1,|add|replace|accumulate",2},
    {"animation-range","normal","3,-lp|normal|contain|scroll|cover|entry|exit",0},
    {"animation-range-end","normal","2,-lp|normal|contain|scroll|cover|entry|exit",2},
    {"animation-range-start","normal","2,-lp|normal|contain|scroll|cover|entry|exit",2},
    {"animation-timeline","auto","1,D|auto|none|scroll(|view(",2},
    {"animation-trigger","none","1|none",2},
    {"app-region","none","1|none|no-drag|drag",3},
    {"baseline-shift","0px","1-lpni|baseline|sub|super",2},
    {"baseline-source","auto","1|auto|first|last",2},
    {"border-image-outset","0","4lni",2},
    {"border-image-repeat","stretch","2|stretch|round|repeat",2},
    {"border-image-slice","100%","4pni|+fill",2},
    {"border-image-source","none","1u|none|linear-gradient(",2},
    {"border-image-width","1","4lpni|auto",2},
    {"border-shape","none","3|none|+content-box|+border-box|+padding-box|+fill-box|+stroke-box|+view-box|+margin-box|circle(|ellipse(|inset(|path(|polygon(|rect(|shape(",2},
    {"buffered-rendering","auto","1|auto|static",2},
    {"caret-animation","auto","1|auto|manual",3},
    {"caret-shape","auto","1|auto|block|bar|underscore",3},
    {"color-interpolation","srgb","1|auto|srgb|linearrgb",3},
    {"color-interpolation-filters","linearrgb","1|auto|srgb|linearrgb",3},
    {"color-rendering","auto","1|auto|optimizespeed|optimizequality",3},
    {"column-fill","balance","1|auto|balance",2},
    {"column-height","auto","1l|auto",2},
    {"column-rule-break","normal","1|normal|none|intersection",2},
    {"column-rule-inset","0px","2/-lp",0},
    {"column-rule-inset-cap","0px","2-lp",0},
    {"column-rule-inset-cap-end","0px","1-lp",2},
    {"column-rule-inset-cap-start","0px","1-lp",2},
    {"column-rule-inset-end","0px","1-lp",0},
    {"column-rule-inset-junction","0px","2-lp",0},
    {"column-rule-inset-junction-end","0px","1-lp",2},
    {"column-rule-inset-junction-start","0px","1-lp",2},
    {"column-rule-inset-start","0px","1-lp",0},
    {"column-rule-visibility-items","normal","1|normal|all|around",2},
    {"column-wrap","auto","1|auto|nowrap|wrap",2},
    {"contain-intrinsic-block-size","none","2l|none|+auto",2},
    {"contain-intrinsic-height","none","2l|none|+auto",2},
    {"contain-intrinsic-inline-size","none","2l|none|+auto",2},
    {"contain-intrinsic-size","none","3l|none|+auto",2},
    {"contain-intrinsic-width","none","2l|none|+auto",2},
    {"corner-block-end-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-block-start-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-bottom-left-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-bottom-right-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-bottom-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-end-end-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-end-start-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-inline-end-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-inline-start-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-left-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-right-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-shape","superellipse(1)","4|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"corner-start-end-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-start-start-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-top-left-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-top-right-shape","superellipse(1)","1|square|round|bevel|squircle|notch|scoop|superellipse(",2},
    {"corner-top-shape","superellipse(1)","2|square|round|bevel|squircle|notch|scoop|superellipse(",0},
    {"cx","0px","1-lpni",2},
    {"cy","0px","1-lpni",2},
    {"d","none","1|none|path(",2},
    {"dynamic-range-limit","no-limit","1|no-limit|standard|constrained",3},
    {"field-sizing","fixed","1|fixed|content",2},
    {"flex-line-count","1","1i",2},
    {"flood-color","rgb(0, 0, 0)","1c",2},
    {"flood-opacity","1","1pni",2},
    {"font-feature-settings","normal","2,s+n|normal|+on|+off",3},
    {"font-kerning","auto","1|normal|auto|none",3},
    {"font-language-override","normal","1s|normal",3},
    {"font-optical-sizing","auto","1|auto|none",3},
    {"font-palette","normal","1D|normal|light|dark",3},
    {"font-size-adjust","none","2ni|none|from-font|+ex-height|+cap-height|+ch-width|+ic-width|+ic-height",3},
    {"font-stretch","100%","1p|normal|ultra-condensed|condensed|semi-condensed|expanded|ultra-expanded|semi-expanded|extra-condensed|extra-expanded",3},
    {"font-synthesis","weight style small-caps","3|none|small-caps|weight|style",1},
    {"font-synthesis-small-caps","auto","1|auto|none",3},
    {"font-synthesis-style","auto","1|auto|none",3},
    {"font-synthesis-weight","auto","1|auto|none",3},
    {"font-variant-alternates","normal","4|normal|historical-forms|styleset(|stylistic(",3},
    {"font-variant-east-asian","normal","3|normal|jis78|jis83|jis90|jis04|simplified|traditional|full-width|proportional-width|ruby",3},
    {"font-variant-emoji","normal","1|normal|text|emoji|unicode",3},
    {"font-variant-ligatures","normal","3|normal|none|common-ligatures|no-common-ligatures|discretionary-ligatures|historical-ligatures|contextual|no-contextual",3},
    {"font-variant-numeric","normal","3|normal|lining-nums|oldstyle-nums|proportional-nums|tabular-nums|diagonal-fractions|stacked-fractions|ordinal|slashed-zero",3},
    {"font-variant-position","normal","1|normal|sub|super",3},
    {"font-variation-settings","normal","2,s+n|normal",3},
    {"forced-color-adjust","auto","1|auto|none|preserve-parent-color",3},
    {"frame-sizing","auto","1|auto",2},
    {"hyphenate-character","auto","1s|auto",3},
    {"hyphenate-limit-chars","auto","3i|auto",3},
    {"image-orientation","from-image","1|none|from-image",3},
    {"initial-letter","normal","2i|normal",2},
    {"interactivity","auto","1|auto|inert",3},
    {"interest-delay","normal","2t|normal",0},
    {"interest-delay-end","normal","1t|normal",2},
    {"interest-delay-start","normal","1t|normal",2},
    {"interpolate-size","numeric-only","1|allow-keywords|numeric-only",3},
    {"lighting-color","rgb(255, 255, 255)","1c",2},
    {"line-break","auto","1|normal|auto|anywhere|loose|strict",3},
    {"margin-trim","none","1|none|block|block-start",2},
    {"marker","none","1u|none",1},
    {"mask-clip","border-box","1,|content-box|border-box|padding-box|fill-box|stroke-box|view-box",2},
    {"mask-composite","add","1,|add|subtract|intersect|exclude",2},
    {"mask-mode","match-source","1,|alpha|luminance|match-source",2},
    {"mask-origin","border-box","1,|content-box|border-box|padding-box|fill-box|stroke-box|view-box",2},
    {"mask-type","luminance","1|alpha|luminance",2},
    {"math-depth","0","1i",3},
    {"math-shift","normal","1|normal|compact",3},
    {"math-style","normal","1|normal|compact",3},
    {"object-view-box","none","1|none|inset(|rect(",2},
    {"offset","none 0px auto 0deg","3/-lpu+a|normal|center|left|right|auto|none|top|bottom|content-box|border-box|padding-box|fill-box|stroke-box|view-box|+reverse|circle(|ellipse(|inset(|path(|polygon(|ray(|rect(|shape(",0},
    {"offset-anchor","auto","2-lp|center|left|right|auto|top|bottom",2},
    {"offset-distance","0px","1-lp",2},
    {"offset-path","none","2u|none|content-box|border-box|padding-box|fill-box|stroke-box|view-box|circle(|ellipse(|inset(|path(|polygon(|ray(|rect(|shape(",2},
    {"offset-position","normal","2-lp|normal|center|left|right|auto|top|bottom",2},
    {"offset-rotate","auto 0deg","2a|auto|reverse",2},
    {"orphans","2","1i",3},
    {"overflow-anchor","auto","1|auto|none|visible",2},
    {"overflow-clip-margin","0px","2-l|content-box|border-box|padding-box",2},
    {"overlay","none","1|auto|none",2},
    {"overscroll-behavior","auto","2|auto|none|contain|chain",0},
    {"overscroll-behavior-block","auto","1|auto|none|contain|chain",2},
    {"overscroll-behavior-inline","auto","1|auto|none|contain|chain",2},
    {"overscroll-behavior-x","auto","1|auto|none|contain|chain",2},
    {"overscroll-behavior-y","auto","1|auto|none|contain|chain",2},
    {"page","auto","1dD|normal|auto|none",0},
    {"paint-order","normal","3|normal|fill|stroke|markers",3},
    {"position-anchor","normal","1D|normal|auto|none",2},
    {"position-area","none","2|start|end|center|left|right|self-start|self-end|none|top|bottom|inline-start|inline-end|block-start",2},
    {"position-try","none","3,D|start|end|center|left|right|self-start|self-end|none|top|bottom|inline-start|inline-end|flip-block|flip-inline|flip-start|block-start|+normal|+most-width|+most-height",0},
    {"position-try-fallbacks","none","3,D|start|end|center|left|right|self-start|self-end|none|top|bottom|inline-start|inline-end|flip-block|flip-inline|flip-start|block-start",2},
    {"position-try-order","normal","1|normal|most-width|most-height",2},
    {"position-visibility","anchor-visible","2|always|anchors-visible|no-overflow",2},
    {"print-color-adjust","economy","1|exact|economy",3},
    {"r","0px","1lpni",2},
    {"reading-flow","normal","1|normal|flex-visual|flex-flow|grid-rows|grid-columns|grid-order|source-order",2},
    {"reading-order","0","1i",2},
    {"row-rule","3px rgb(0, 0, 0)","3,lc|none|hidden|solid|dashed|dotted|double|groove|ridge|inset|outset|thin",0},
    {"row-rule-break","normal","1|normal|none|intersection",2},
    {"row-rule-color","rgb(0, 0, 0)","1,c",2},
    {"row-rule-inset","0px","2/-lp",0},
    {"row-rule-inset-cap","0px","2-lp",0},
    {"row-rule-inset-cap-end","0px","1-lp",2},
    {"row-rule-inset-cap-start","0px","1-lp",2},
    {"row-rule-inset-end","0px","1-lp",0},
    {"row-rule-inset-junction","0px","2-lp",0},
    {"row-rule-inset-junction-end","0px","1-lp",2},
    {"row-rule-inset-junction-start","0px","1-lp",2},
    {"row-rule-inset-start","0px","1-lp",0},
    {"row-rule-style","none","1,|none|hidden|solid|dashed|dotted|double|groove|ridge|inset|outset",2},
    {"row-rule-visibility-items","normal","1|normal|all|around",2},
    {"row-rule-width","3px","1,l|thin",2},
    {"ruby-align","space-around","1|start|center|space-between|space-around",3},
    {"ruby-overhang","auto","1|auto|none",3},
    {"ruby-position","over","1|over|under",3},
    {"rule","3px rgb(0, 0, 0)","3,lc|none|hidden|solid|dashed|dotted|double|groove|ridge|inset|outset|thin",0},
    {"rule-break","normal","1|normal|none|intersection",0},
    {"rule-color","rgb(0, 0, 0)","1,c",0},
    {"rule-inset","0px","2/-lp",0},
    {"rule-inset-cap","0px","2-lp",0},
    {"rule-inset-end","0px","1-lp",0},
    {"rule-inset-junction","0px","2-lp",0},
    {"rule-inset-start","0px","1-lp",0},
    {"rule-overlap","row-over-column","1",2},
    {"rule-style","none","1,|none|hidden|solid|dashed|dotted|double|groove|ridge|inset|outset",0},
    {"rule-visibility-items","normal","1|normal|all|around",0},
    {"rule-width","3px","1,l|thin",0},
    {"rx","auto","1lpni|auto",2},
    {"ry","auto","1lpni|auto",2},
    {"scroll-axis-lock","auto","1|auto|none",2},
    {"scroll-initial-target","none","1|none|nearest",2},
    {"scroll-margin","0px","4-l",0},
    {"scroll-margin-block","0px","2-l",0},
    {"scroll-margin-block-end","0px","1-l",2},
    {"scroll-margin-block-start","0px","1-l",2},
    {"scroll-margin-bottom","0px","1-l",2},
    {"scroll-margin-inline","0px","2-l",0},
    {"scroll-margin-inline-end","0px","1-l",2},
    {"scroll-margin-inline-start","0px","1-l",2},
    {"scroll-margin-left","0px","1-l",2},
    {"scroll-margin-right","0px","1-l",2},
    {"scroll-margin-top","0px","1-l",2},
    {"scroll-marker-group","none","1|none|before|after",2},
    {"scroll-padding","auto","4lp|auto",0},
    {"scroll-padding-block","auto","2lp|auto",0},
    {"scroll-padding-block-end","auto","1lp|auto",2},
    {"scroll-padding-block-start","auto","1lp|auto",2},
    {"scroll-padding-bottom","auto","1lp|auto",2},
    {"scroll-padding-inline","auto","2lp|auto",0},
    {"scroll-padding-inline-end","auto","1lp|auto",2},
    {"scroll-padding-inline-start","auto","1lp|auto",2},
    {"scroll-padding-left","auto","1lp|auto",2},
    {"scroll-padding-right","auto","1lp|auto",2},
    {"scroll-padding-top","auto","1lp|auto",2},
    {"scroll-snap-align","none","2|start|end|center|none",2},
    {"scroll-snap-stop","normal","1|normal|always",2},
    {"scroll-snap-type","none","2|none|inline|block|both|x|y|+mandatory|+proximity",2},
    {"scroll-target-group","none","1|auto|none",2},
    {"scroll-timeline","none","2,D|none|+inline|+block|+x|+y",0},
    {"scroll-timeline-axis","block","1,|inline|block|x|y",2},
    {"scroll-timeline-name","none","1,D|none",2},
    {"scrollbar-gutter","auto","2|auto|stable|+both-edges",2},
    {"shape-rendering","auto","1|auto|optimizespeed|geometricprecision",3},
    {"speak","normal","1|normal|none|digits|literal-punctuation|spell-out",3},
    {"text-autospace","no-autospace","1|normal|no-autospace",3},
    {"text-box","normal","3|normal|auto|none|text|trim-start|trim-end|trim-both|+alphabetic|+cap|+ex",0},
    {"text-box-edge","auto","2|auto|text|+alphabetic|+cap|+ex",3},
    {"text-box-trim","none","1|none|trim-start|trim-end|trim-both",2},
    {"text-combine-upright","none","1|none|all",3},
    {"text-decoration-inset","0px","2-lp|auto",2},
    {"text-decoration-skip-ink","auto","1|auto|none|all",3},
    {"text-emphasis","none rgb(0, 0, 0)","3cs|none|circle|dot|triangle|sesame|double-circle|filled|open",1},
    {"text-emphasis-color","rgb(0, 0, 0)","1c",3},
    {"text-emphasis-position","over","2|over|under|+left|+right",3},
    {"text-emphasis-style","none","2s|none|circle|dot|triangle|sesame|double-circle|filled|open",3},
    {"text-fit","none","1|none",2},
    {"text-justify","auto","1|auto|none|inter-word|inter-character|distribute",3},
    {"text-orientation","mixed","1|mixed|upright|sideways|sideways-right",3},
    {"text-rendering","auto","1|auto|optimizespeed|optimizelegibility|geometricprecision",3},
    {"text-size-adjust","auto","1p|auto|none",3},
    {"text-spacing-trim","normal","1|normal|trim-start",3},
    {"text-underline-position","auto","2|left|right|auto|under|from-font",3},
    {"timeline-scope","none","1,D|none",2},
    {"timeline-trigger","none","3,/-lpD|normal|auto|none|contain|scroll|cover|entry|exit|scroll(|view(",0},
    {"timeline-trigger-activation-range","normal","3,-lp|normal|contain|scroll|cover|entry|exit",0},
    {"timeline-trigger-activation-range-end","normal","2,-lp|normal|contain|scroll|cover|entry|exit",2},
    {"timeline-trigger-activation-range-start","normal","2,-lp|normal|contain|scroll|cover|entry|exit",2},
    {"timeline-trigger-active-range","auto","3,-lp|normal|auto|contain|scroll|cover|entry|exit",0},
    {"timeline-trigger-active-range-end","auto","2,-lp|normal|auto|contain|scroll|cover|entry|exit",2},
    {"timeline-trigger-active-range-start","auto","2,-lp|normal|auto|contain|scroll|cover|entry|exit",2},
    {"timeline-trigger-name","none","1,D|none",2},
    {"timeline-trigger-source","auto","1,D|auto|none|scroll(|view(",2},
    {"touch-action","auto","3|auto|none|manipulation|pan-x|pan-y|pan-left|pan-right|pan-up|pan-down|pinch-zoom",2},
    {"transform-box","view-box","1|content-box|border-box|fill-box|stroke-box|view-box",2},
    {"transition-behavior","normal","1,|normal|allow-discrete",2},
    {"trigger-scope","none","1,D|none|all",2},
    {"view-timeline","none","3,D+lp|none|+auto|+inline|+block|+x|+y",0},
    {"view-timeline-axis","block","1,|inline|block|x|y",2},
    {"view-timeline-inset","auto","2,-lp|auto",2},
    {"view-timeline-name","none","1,D|none",2},
    {"view-transition-class","none","4dD|normal|auto|none",2},
    {"view-transition-group","normal","1dD|normal|auto|none",2},
    {"view-transition-name","none","1dD|normal|none",2},
    {"view-transition-scope","none","1|none|all",2},
    {"widows","2","1i",3},
    {"window-drag","none","1|none|move",3},
    {"x","0px","1-lpni",2},
    {"y","0px","1-lpni",2},
    {"zoom","1","1pni|normal",2},
};
#define KEPT (sizeof(kept)/sizeof(*kept))
int css_kept_find(const char *s,size_t n){ /* -1: none */
    char b[64];if(n>=sizeof(b))return -1;
    for(size_t i=0;i<n;i++)b[i]=(char)(s[i]>='A'&&s[i]<='Z'?s[i]+32:s[i]);
    b[n]=0;const char *q=b;
    for(int again=0;again<2;again++){
        size_t lo=0,hi=KEPT;while(lo<hi){size_t m=(lo+hi)/2;int k=strcmp(q,kept[m].name);if(!k)return (int)m;if(k<0)hi=m;else lo=m+1;}
        if(strncmp(b,"-webkit-",8))break;
        q=b+8;
    }
    return -1;
}
const char *css_kept_name(unsigned i,int *listed){if(i>=KEPT)return NULL;if(listed)*listed=(kept[i].flags&2)!=0;return kept[i].name;}
const char *css_kept_initial(int i){return kept[i].initial;}
int css_kept_inherited(int i){return kept[i].flags&1;}
/* Shorthands among them: the name of the whole, which part of how many. */
static const struct {const char *name,*whole;uint8_t part,of;} pieces[]={
    {"scroll-margin-top","scroll-margin",0,4},{"scroll-margin-right","scroll-margin",1,4},{"scroll-margin-bottom","scroll-margin",2,4},{"scroll-margin-left","scroll-margin",3,4},
    {"scroll-padding-top","scroll-padding",0,4},{"scroll-padding-right","scroll-padding",1,4},{"scroll-padding-bottom","scroll-padding",2,4},{"scroll-padding-left","scroll-padding",3,4},
    {"overscroll-behavior-x","overscroll-behavior",0,2},{"overscroll-behavior-y","overscroll-behavior",1,2},{"contain-intrinsic-width","contain-intrinsic-size",0,2},{"contain-intrinsic-height","contain-intrinsic-size",1,2},
    {"scroll-margin-top","scroll-margin-block",0,2},{"scroll-margin-bottom","scroll-margin-block",1,2},{"scroll-margin-left","scroll-margin-inline",0,2},{"scroll-margin-right","scroll-margin-inline",1,2},
    {"scroll-margin-top","scroll-margin-block-start",0,1},{"scroll-margin-bottom","scroll-margin-block-end",0,1},{"scroll-margin-left","scroll-margin-inline-start",0,1},{"scroll-margin-right","scroll-margin-inline-end",0,1},
    {"scroll-padding-top","scroll-padding-block",0,2},{"scroll-padding-bottom","scroll-padding-block",1,2},{"scroll-padding-left","scroll-padding-inline",0,2},{"scroll-padding-right","scroll-padding-inline",1,2},
    {"scroll-padding-top","scroll-padding-block-start",0,1},{"scroll-padding-bottom","scroll-padding-block-end",0,1},{"scroll-padding-left","scroll-padding-inline-start",0,1},{"scroll-padding-right","scroll-padding-inline-end",0,1},
    {"text-emphasis-style","text-emphasis",0,0},{"text-emphasis-color","text-emphasis",1,0},{"scroll-timeline-name","scroll-timeline",0,2},{"scroll-timeline-axis","scroll-timeline",1,2},
};
const char *css_kept_piece(const char *s,size_t n,int k){for(size_t i=0;i<sizeof(pieces)/sizeof(*pieces);i++)if(pieces[i].of!=1&&css_word(s,n,pieces[i].whole)&&!k--)return pieces[i].name;return NULL;}
char *css_kept_part(int want,const char *name,const char *value){ /* what a declaration of `name` says about `want`; NULL: nothing */
    if(!strcmp(kept[want].name,name))return strdup(value);
    for(size_t i=0;i<sizeof(pieces)/sizeof(*pieces);i++){
        if(strcmp(pieces[i].name,kept[want].name)||strcmp(pieces[i].whole,name))continue;
        css_cur_t c={value,value+strlen(value)};const char *at[4]={0};size_t n[4]={0};int k=0;
        for(css_skip_ws(&c);c.p<c.end&&k<4;css_skip_ws(&c)){at[k]=c.p;css_tok_t t=css_next(&c);if(t.t==CSS_T_FUNC)css_block(&c,')');n[k]=(size_t)(c.p-at[k]);k++;}
        int p=pieces[i].part,of=pieces[i].of;if(!k)return NULL;
        if(!of){ /* text-emphasis: the color is what looks like one */
            for(int j=0;j<k;j++){css_color_t q;if(css_parse_color(at[j],n[j],NULL,&q)==(p==1))return strndup(at[j],n[j]);}
            return NULL;
        }
        if(of==4&&p==3&&k<4)p=1;
        if(p>=k)p=0;
        return strndup(at[p],n[p]);
    }
    return NULL;
}
/* ---- is the value right? ---- */
static int listed(const char *words,const css_tok_t *t,int func,int *alone){
    *alone=1;
    for(const char *w=strchr(words,'|');w;w=strchr(w,'|')){
        w++;int plus=*w=='+';w+=plus;size_t n=strcspn(w,"|");int f=n&&w[n-1]=='(';if(f)n--;
        if(f==func&&n==t->n&&!strncasecmp(w,t->s,n)){*alone=!plus;return 1;}
    }
    return 0;
}
int css_kept_valid(int i,const char *v,size_t len){
    const char *y=kept[i].syntax;int most=*y++-'0';size_t head=strcspn(y,"|");char types[24];if(head>=sizeof(types))return 0;
    memcpy(types,y,head);types[head]=0;char *plus=strchr(types,'+');int comma=strchr(types,',')!=NULL,slash=strchr(types,'/')!=NULL,minus=strchr(types,'-')!=NULL;
    css_cur_t c={v,v+len};int n=0,alone=0,any=0;
    for(;;){
        css_skip_ws(&c);css_cur_t at=c;css_tok_t t=css_next(&c);if(t.t==CSS_T_END)return n>0&&(alone||n>1);
        if(t.t==CSS_T_DELIM&&t.c==','){if(!comma||!n||!alone)return 0;n=0;alone=0;continue;}
        if(t.t==CSS_T_DELIM&&t.c=='/'){if(!slash||!any)return 0;n=0;alone=1;continue;}
        if(++n>most)return 0;
        any=1;const char *ok=NULL;int yes=0;
        if(t.t==CSS_T_STRING)ok=strchr(types,'s');
        else if(t.t==CSS_T_URL)ok=strchr(types,'u');
        else if(t.t==CSS_T_IDENT||t.t==CSS_T_FUNC){
            int fn=t.t==CSS_T_FUNC,one;yes=listed(y+head,&t,fn,&one);if(yes&&one)alone=1;
            if(!yes){
                css_color_t q;int now,kind;css_value_t u;css_cur_t k=at;
                if(!fn&&t.n>2&&t.s[0]=='-'&&t.s[1]=='-')ok=strchr(types,'D');
                else if((strchr(types,'c'))&&css_read_color(&k,NULL,&q,&now)){ok=strchr(types,'c');c=k;goto typed;}
                else if(fn&&css_is(&t,"url"))ok=strchr(types,'u');
                else if(fn){k=at;if(css_read_number(&k,NULL,&kind,&u)&&(ok=strpbrk(types,kind==1?"lp":kind==2?"a":kind==3?"t":"ni"))){c=k;goto typed;}}
                else ok=strchr(types,'d');
            }
            if(fn&&(yes||ok))css_block(&c,')');
        }else if(t.t==CSS_T_HASH){css_color_t q;int now;css_cur_t k=at;if(css_read_color(&k,NULL,&q,&now)){ok=strchr(types,'c');c=k;}}
        else{
            css_value_t u;int kind;css_cur_t k=at;if(!css_read_number(&k,NULL,&kind,&u))return 0;
            c=k;if(!minus&&t.v<0)return 0;
            ok=t.t==CSS_T_PCT?strchr(types,'p'):kind==1?strchr(types,'l'):kind==2?strchr(types,'a'):kind==3?strchr(types,'t'):kind==0&&t.v==0&&strchr(types,'l')?strchr(types,'l'):kind==0?(t.integer?strpbrk(types,"ni"):strchr(types,'n')):NULL;
        }
typed:
        if(!yes&&!ok)return 0;
        if(ok&&!(plus&&ok>plus))alone=1;
    }
}
/* ---- how values are written back ---- */
typedef struct { char *s; size_t n,cap; } text_t;
static void put(text_t *o,const char *s,size_t n){if(o->n+n+1>o->cap){size_t k=(o->n+n+1)*2;char *p=realloc(o->s,k);if(!p)return;o->s=p;o->cap=k;}memcpy(o->s+o->n,s,n);o->n+=n;o->s[o->n]=0;}
static void puts_(text_t *o,const char *s){put(o,s,strlen(s));}
static void lower(text_t *o,const char *s,size_t n){size_t at=o->n;put(o,s,n);for(size_t i=at;i<o->n;i++)if(o->s[i]>='A'&&o->s[i]<='Z')o->s[i]=(char)(o->s[i]+32);}
static void number(text_t *o,double v){char b[48];snprintf(b,sizeof(b),"%.6g",v==0?0:v);if(strchr(b,'e'))snprintf(b,sizeof(b),"%.0f",v);puts_(o,b);}
static void color(text_t *o,css_color_t c){char b[64];css_style_t *s=calloc(1,sizeof(*s));if(s){s->color=c;css_serialize(s,CSS_P_COLOR,b,sizeof(b));puts_(o,b);}free(s);}
static void quoted(text_t *o,const char *s,size_t n){ /* escapes stay */
    put(o,"\"",1);for(size_t i=0;i<n;i++){if(s[i]=='\\'&&i+1<n){if(s[i+1]=='\''){i++;put(o,"'",1);}else{put(o,s+i,2);i++;}}else if(s[i]=='"')put(o,"\\\"",2);else put(o,s+i,1);}
    put(o,"\"",1);
}
static void walk(text_t *o,css_cur_t c,int how,const css_env_t *e,int depth){
    int space=0,first=1,lengths=how&CSS_TIDY_LENGTHS;
    for(;;){
        css_cur_t at=c;css_tok_t t=css_next(&c);
        if(t.t==CSS_T_END)return;
        if(t.t==CSS_T_WS){space=1;continue;}
        if(t.t==CSS_T_DELIM&&(t.c==','||(t.c=='/'&&!(how&CSS_TIDY_RAW)))){puts_(o,t.c==','?", ":" / ");space=0;first=1;continue;}
        if(space&&!first)put(o," ",1);
        space=0;first=0;
        switch(t.t){
        case CSS_T_IDENT:{
            css_color_t q;if(e&&!css_is(&t,"auto")&&!css_is(&t,"none")&&css_parse_color(t.s,t.n,e,&q)){color(o,q);break;}
            if(how&CSS_TIDY_LOWER||css_is(&t,"auto")||css_is(&t,"none")||css_is(&t,"inherit")||css_is(&t,"initial")||css_is(&t,"unset")||css_is(&t,"currentcolor"))lower(o,t.s,t.n);else put(o,t.s,t.n);
            break;
        }
        case CSS_T_HASH:{css_color_t q;int now;css_cur_t k=at;if(css_read_color(&k,e,&q,&now)){color(o,q);c=k;}else put(o,at.p,(size_t)(c.p-at.p));break;}
        case CSS_T_STRING:quoted(o,t.s,t.n);break;
        case CSS_T_URL:puts_(o,"url(");quoted(o,t.s,t.n);puts_(o,")");break;
        case CSS_T_NUM:number(o,t.v);if(t.v==0&&lengths)puts_(o,"px");break;
        case CSS_T_PCT:number(o,t.v);puts_(o,"%");break;
        case CSS_T_DIM:{
            int kind;css_value_t v;css_cur_t k=at;
            if(e&&css_read_number(&k,e,&kind,&v)&&kind==1&&!v.kind){css_len_t l=css_compute_len(&v,e);if(l.pct==0){number(o,l.px);puts_(o,"px");break;}}
            number(o,t.v);lower(o,t.unit,t.unit_n);break;
        }
        case CSS_T_FUNC:{
            css_color_t q;int now;css_cur_t k=at;css_cur_t in=css_block(&c,')');
            if(t.n<6&&(css_is(&t,"rgb")||css_is(&t,"rgba")||css_is(&t,"hsl")||css_is(&t,"hsla")||css_is(&t,"hwb"))&&css_read_color(&k,e,&q,&now)){color(o,q);break;}
            if(css_is(&t,"var")||css_is(&t,"env")||depth>20){put(o,at.p,(size_t)(c.p-at.p));break;}
            lower(o,t.s,t.n);put(o,"(",1);
            if(css_is(&t,"url")){css_tok_t u=css_next_solid(&in);quoted(o,u.s,u.n);}
            else{
                int sub=how&CSS_TIDY_LOWER;static const char *const sizes[]={"translate","inset","circle","ellipse","polygon","blur","drop-shadow","linear-gradient","radial-gradient","minmax","fit-content","perspective"};
                for(size_t i=0;i<sizeof(sizes)/sizeof(*sizes);i++)if(t.n>=strlen(sizes[i])&&strcasestr(t.s,sizes[i])&&strcasestr(t.s,sizes[i])<t.s+t.n)sub|=CSS_TIDY_LENGTHS;
                if(css_is(&t,"calc")||css_is(&t,"min")||css_is(&t,"max")||css_is(&t,"clamp"))sub=(sub&~CSS_TIDY_LENGTHS);
                walk(o,in,sub,e,depth+1);
            }
            put(o,")",1);break;
        }
        default:if(t.c=='('||t.c=='['){css_cur_t in=css_block(&c,t.c=='('?')':']');put(o,&t.c,1);walk(o,in,how,e,depth+1);put(o,t.c=='('?")":"]",1);}else put(o,at.p,(size_t)(c.p-at.p));
        }
    }
}
char *css_tidy(const char *v,size_t n,int how,const css_env_t *e){ /* e: as a computed value; free() */
    text_t o={0};while(n&&(unsigned char)*v<=' '){v++;n--;}
    while(n&&(unsigned char)v[n-1]<=' ')n--;
    if(memmem(v,n,"var(",4)||memmem(v,n,"env(",4))return strndup(v,n);
    walk(&o,(css_cur_t){v,v+n},how,e,0);return o.s?o.s:strdup("");
}
