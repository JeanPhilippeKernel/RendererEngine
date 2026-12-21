#include <ZEngine/UI/ZUIFont.h>
#include <ZEngine/UI/ZUILayout.h>
#include <cmath>

namespace ZEngine::UI
{
    // Padding helpers: [0]=left [1]=top [2]=right [3]=bottom
    static inline float PadStart(const ZUIBox* b, int axis)
    {
        return (axis == 0) ? b->Padding[0] : b->Padding[1];
    }
    static inline float PadEnd(const ZUIBox* b, int axis)
    {
        return (axis == 0) ? b->Padding[2] : b->Padding[3];
    }

    // Total Gap between in-flow children of @p box along its layout axis.
    // Floated children are positioned absolutely, so they neither take a gap nor receive one.
    static inline float GapTotal(const ZUIBox* box)
    {
        if (box->Gap == 0.f)
        {
            return 0.f;
        }
        const int axis = (int) box->LayoutAxis;
        uint32_t  flow = 0;
        for (const ZUIBox* c = box->FirstChild; c; c = c->NextSib)
        {
            const bool floated = (axis == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
            if (!floated)
            {
                ++flow;
            }
        }
        return (flow > 1) ? box->Gap * (float) (flow - 1) : 0.f;
    }

    void ZUILayoutSolve(ZUIContext* ctx)
    {
        if (!ctx->Root)
        {
            return;
        }

        uint32_t max           = ctx->MaxBoxesPerFrame;

        ZUIBox** nodes         = ZPushArray<ZUIBox*>(&ctx->FrameArena, max);
        ZUIBox** dfs_stack     = ZPushArray<ZUIBox*>(&ctx->FrameArena, max);
        uint32_t node_count    = 0;
        uint32_t stack_top     = 0;

        dfs_stack[stack_top++] = ctx->Root;
        while (stack_top > 0 && node_count < max)
        {
            ZUIBox* box         = dfs_stack[--stack_top];
            nodes[node_count++] = box;
            for (ZUIBox* c = box->LastChild; c; c = c->PrevSib)
            {
                if (stack_top < max)
                {
                    dfs_stack[stack_top++] = c;
                }
            }
        }

        // HOT PATH — runs every frame, no heap allocation allowed.
        // Pass 1 — post-order: intrinsic sizes (Pixels, Text, ChildrenSum)
        // Padding is included in ChildrenSum totals.
        for (uint32_t i = node_count; i > 0; --i)
        {
            ZUIBox* box    = nodes[i - 1];
            int     layout = (int) box->LayoutAxis;

            for (int axis = 0; axis < 2; ++axis)
            {
                ZUISize s = box->Size[axis];
                switch (s.Kind)
                {
                    case ZUISizeKind::Pixels:
                        box->ComputedSize[axis] = s.Value;
                        break;

                    case ZUISizeKind::Text:
                    {
                        float text_size[2] = {0.f, 0.f};
                        if (ctx->GetFont(box->FontSize) && box->Label.Ptr)
                        {
                            ZUIMeasureText(ctx->GetFont(box->FontSize), box->Label.Ptr, box->Label.Len, text_size);
                        }
                        // Include padding so text never clips its containing box
                        box->ComputedSize[axis] = text_size[axis] * ZUIBoxTextScale(box) + PadStart(box, axis) + PadEnd(box, axis);
                        break;
                    }

                    case ZUISizeKind::ChildrenSum:
                    {
                        float ps    = PadStart(box, axis);
                        float pe    = PadEnd(box, axis);
                        float accum = ps + pe;
                        if (axis == layout)
                        {
                            for (ZUIBox* c = box->FirstChild; c; c = c->NextSib)
                            {
                                bool floated = (axis == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
                                if (!floated)
                                {
                                    accum += c->ComputedSize[axis];
                                }
                            }
                            accum += GapTotal(box);
                        }
                        else
                        {
                            float mx = 0.f;
                            for (ZUIBox* c = box->FirstChild; c; c = c->NextSib)
                            {
                                bool floated = (axis == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
                                if (!floated && c->ComputedSize[axis] > mx)
                                {
                                    mx = c->ComputedSize[axis];
                                }
                            }
                            accum = mx + ps + pe;
                        }
                        box->ComputedSize[axis] = accum;
                        break;
                    }

                    default:
                        break; // Fill / ParentPercent deferred to Pass 2
                }
                box->ComputedSize[axis] = fmaxf(box->ComputedSize[axis], box->MinSize[axis]);
            }
        }

        // HOT PATH — runs every frame, no heap allocation allowed.
        // Pass 2 — pre-order: extrinsic sizes + screen positions
        // Fill subtracts parent padding from available space.
        // Child placement starts at parent->ScreenMin + parent padding.
        // Pass 2a: resolve extrinsic sizes only (no positions yet)
        for (uint32_t i = 0; i < node_count; ++i)
        {
            ZUIBox* box    = nodes[i];
            ZUIBox* parent = box->Parent;
            int     layout = parent ? (int) parent->LayoutAxis : 0;

            for (int axis = 0; axis < 2; ++axis)
            {
                ZUISize s = box->Size[axis];
                switch (s.Kind)
                {
                    case ZUISizeKind::ParentPercent:
                        box->ComputedSize[axis] = parent ? parent->ComputedSize[axis] * s.Value : 0.f;
                        break;

                    case ZUISizeKind::Fill:
                    {
                        if (!parent)
                        {
                            box->ComputedSize[axis] = 0.f;
                            break;
                        }
                        float ps = PadStart(parent, axis);
                        float pe = PadEnd(parent, axis);
                        if (axis != layout)
                        {
                            box->ComputedSize[axis] = parent->ComputedSize[axis] - ps - pe;
                        }
                        else
                        {
                            float    non_fill = 0.f;
                            uint32_t fill_n   = 0;
                            for (ZUIBox* sib = parent->FirstChild; sib; sib = sib->NextSib)
                            {
                                // Floated siblings are positioned absolutely — they do
                                // not participate in the flow layout or Fill budget.
                                bool floated = (axis == 0) ? !!(sib->Flags & ZUI_FloatX) : !!(sib->Flags & ZUI_FloatY);
                                if (floated)
                                {
                                    continue;
                                }
                                if (sib->Size[axis].Kind == ZUISizeKind::Fill)
                                {
                                    ++fill_n;
                                }
                                else
                                {
                                    non_fill += sib->ComputedSize[axis];
                                }
                            }
                            float remaining         = parent->ComputedSize[axis] - ps - pe - non_fill - GapTotal(parent);
                            box->ComputedSize[axis] = (fill_n > 0) ? remaining / (float) fill_n : 0.f;
                        }
                        break;
                    }

                    default:
                        break;
                }
            }
        }

        // Pass 2.5 — enforce constraints: when children overflow a parent
        // along its layout axis, shrink flexible (low-strictness) children
        // proportionally to absorb the overflow. Prevents panel content from
        // bleeding outside its bounds. Strictness 1.0 = rigid, 0.0 = fully
        // flexible. ZFill defaults to Strictness=0, ZPx to Strictness=1.
        // Scroll regions are intentionally skipped — their content is meant to
        // overflow so that MaxScrollY > 0; constraining it defeats scrolling.
        for (uint32_t i = 0; i < node_count; ++i)
        {
            ZUIBox* box = nodes[i];
            if (!box->FirstChild || (box->Flags & ZUI_Scrollable))
            {
                continue;
            }

            int   axis      = (int) box->LayoutAxis;
            float ps        = PadStart(box, axis);
            float pe        = PadEnd(box, axis);
            float available = box->ComputedSize[axis] - ps - pe;

            float total     = 0.f;
            for (ZUIBox* c = box->FirstChild; c; c = c->NextSib)
            {
                bool floated = (axis == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
                if (!floated)
                {
                    total += c->ComputedSize[axis];
                }
            }
            total          += GapTotal(box);

            float overflow  = total - available;
            if (overflow <= 0.001f)
            {
                continue;
            }

            // Weighted flexibility pool: each child contributes (1-strictness) fraction
            float flex_pool = 0.f;
            for (ZUIBox* c = box->FirstChild; c; c = c->NextSib)
            {
                bool floated = (axis == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
                if (floated)
                {
                    continue;
                }
                float flex = 1.f - c->Size[axis].Strictness;
                if (flex > 0.f)
                {
                    flex_pool += c->ComputedSize[axis] * flex;
                }
            }
            if (flex_pool <= 0.f)
            {
                continue;
            }

            for (ZUIBox* c = box->FirstChild; c; c = c->NextSib)
            {
                bool floated = (axis == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
                if (floated)
                {
                    continue;
                }
                float flex = 1.f - c->Size[axis].Strictness;
                if (flex <= 0.f)
                {
                    continue;
                }
                float share            = c->ComputedSize[axis] * flex / flex_pool;
                c->ComputedSize[axis] -= overflow * share;
                if (c->ComputedSize[axis] < 0.f)
                {
                    c->ComputedSize[axis] = 0.f;
                }
            }
        }

        // Pass 2.75 — resolve main-axis flow (FlowGap / FlowOffset) once per container so
        // Pass 3 stays O(children). Free space is whatever remains after final child sizes
        // and Gap; Fill children and overflow leave none, so alignment is a no-op there.
        for (uint32_t i = 0; i < node_count; ++i)
        {
            ZUIBox* box     = nodes[i];
            box->FlowGap    = box->Gap;
            box->FlowOffset = 0.f;
            if (!box->FirstChild || box->MainAlign == ZUIAlign::Start)
            {
                continue;
            }

            const int axis = (int) box->LayoutAxis;
            uint32_t  flow = 0;
            float     used = 0.f;
            for (ZUIBox* c = box->FirstChild; c; c = c->NextSib)
            {
                const bool floated = (axis == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
                if (!floated)
                {
                    ++flow;
                    used += c->ComputedSize[axis];
                }
            }
            if (flow == 0)
            {
                continue;
            }

            const float free_space = box->ComputedSize[axis] - PadStart(box, axis) - PadEnd(box, axis) - used - box->Gap * (float) (flow - 1);
            if (free_space <= 0.001f)
            {
                continue;
            }

            switch (box->MainAlign)
            {
                case ZUIAlign::Center:
                    box->FlowOffset = free_space * 0.5f;
                    break;
                case ZUIAlign::End:
                    box->FlowOffset = free_space;
                    break;
                case ZUIAlign::SpaceBetween:
                    if (flow > 1)
                    {
                        box->FlowGap = box->Gap + free_space / (float) (flow - 1);
                    }
                    break;
                default:
                    break;
            }
        }

        // Pass 3 — assign screen positions (top-down, after sizes finalized)
        for (uint32_t i = 0; i < node_count; ++i)
        {
            ZUIBox* box    = nodes[i];
            ZUIBox* parent = box->Parent;
            int     layout = parent ? (int) parent->LayoutAxis : 0;

            if (!parent)
            {
                box->ScreenMin[0] = 0.f;
                box->ScreenMin[1] = 0.f;
            }
            else
            {
                for (int axis = 0; axis < 2; ++axis)
                {
                    bool floating = (axis == 0) ? !!(box->Flags & ZUI_FloatX) : !!(box->Flags & ZUI_FloatY);
                    if (floating)
                    {
                        box->ScreenMin[axis] = parent->ScreenMin[axis] + parent->ComputedSize[axis] * box->FloatAnchor[axis] + box->FloatPos[axis];
                    }
                    else if (axis == layout)
                    {
                        float   ps        = PadStart(parent, axis);
                        // Skip floated siblings — they are positioned absolutely and must not
                        // advance the flow cursor for the non-floated children that follow them.
                        ZUIBox* prev_flow = box->PrevSib;
                        while (prev_flow)
                        {
                            bool pf = (axis == 0) ? !!(prev_flow->Flags & ZUI_FloatX) : !!(prev_flow->Flags & ZUI_FloatY);
                            if (!pf)
                            {
                                break;
                            }
                            prev_flow = prev_flow->PrevSib;
                        }
                        if (prev_flow)
                        {
                            box->ScreenMin[axis] = prev_flow->ScreenMax[axis] + parent->FlowGap;
                        }
                        else
                        {
                            // First non-floated child: origin is parent start minus scroll offset.
                            // Guard is prev_flow == nullptr (not !PrevSib) so that a box whose
                            // only preceding siblings are all floated still gets the scroll applied.
                            float scroll = 0.f;
                            if (parent->Flags & ZUI_Scrollable)
                            {
                                ZUIPersistentState* ps_state = ZUIStateGetOrInsert(&ctx->StateStore, parent->Key);
                                if (ps_state)
                                {
                                    scroll = (axis == 1) ? ps_state->ScrollY : ps_state->ScrollX;
                                }
                            }
                            box->ScreenMin[axis] = parent->ScreenMin[axis] + ps - scroll + parent->FlowOffset;
                        }
                    }
                    else
                    {
                        float ps           = PadStart(parent, axis);
                        float cross_offset = 0.f;
                        if (parent->CrossAlign == ZUIAlign::Center || parent->CrossAlign == ZUIAlign::End)
                        {
                            const float free_space = parent->ComputedSize[axis] - ps - PadEnd(parent, axis) - box->ComputedSize[axis];
                            if (free_space > 0.f)
                            {
                                cross_offset = (parent->CrossAlign == ZUIAlign::Center) ? free_space * 0.5f : free_space;
                            }
                        }
                        box->ScreenMin[axis] = parent->ScreenMin[axis] + ps + cross_offset;
                    }
                }
            }

            if (box->Flags & ZUI_Tooltip)
            {
                const float screen[2] = {(float) ctx->ScreenW, (float) ctx->ScreenH};
                for (int axis = 0; axis < 2; ++axis)
                {
                    if (box->ScreenMin[axis] + box->ComputedSize[axis] > screen[axis])
                    {
                        box->ScreenMin[axis] -= box->ComputedSize[axis] + 24.f;
                    }
                    box->ScreenMin[axis] = fmaxf(0.f, fminf(box->ScreenMin[axis], screen[axis] - box->ComputedSize[axis]));
                }
            }
            else if (box->Flags & ZUI_ClampToScreen)
            {
                // Use measured dimensions before positioning descendants and
                // publishing input bounds. No previous-frame size or extra pass.
                const float screen[2] = {(float) ctx->ScreenW, (float) ctx->ScreenH};
                for (int axis = 0; axis < 2; ++axis)
                {
                    box->ScreenMin[axis] = fmaxf(0.f, fminf(box->ScreenMin[axis], screen[axis] - box->ComputedSize[axis]));
                }
            }
            box->ScreenMax[0] = box->ScreenMin[0] + box->ComputedSize[0];
            box->ScreenMax[1] = box->ScreenMin[1] + box->ComputedSize[1];

            // Persist screen rect for next-frame access (e.g. slider width, draw-list positions)
            if (box->Key && (box->Flags & ZUI_Clickable))
            {
                ZUIPersistentState* ps = ZUIStateGetOrInsert(&ctx->StateStore, box->Key);
                if (ps)
                {
                    ps->ScreenMinX = box->ScreenMin[0];
                    ps->ScreenMinY = box->ScreenMin[1];
                    ps->ScreenMaxX = box->ScreenMax[0];
                    ps->ScreenMaxY = box->ScreenMax[1];
                }
            }
        }

        // Pass 4 — compute MaxScrollY / MaxScrollX for every ZUI_Scrollable box.
        // Floated children (scrollbar track/thumb) are excluded — they don't
        // contribute to scrollable content and would inflate MaxScroll otherwise.
        // Padding is subtracted from the visible size: the effective viewport is
        // box.ComputedSize - padding, not the full box size.
        for (uint32_t i = 0; i < node_count; ++i)
        {
            ZUIBox* box = nodes[i];
            if (!(box->Flags & ZUI_Scrollable))
            {
                continue;
            }

            int   layout  = (int) box->LayoutAxis;
            float content = 0.f;
            for (ZUIBox* c = box->FirstChild; c; c = c->NextSib)
            {
                bool floated = (layout == 0) ? !!(c->Flags & ZUI_FloatX) : !!(c->Flags & ZUI_FloatY);
                if (!floated)
                {
                    content += c->ComputedSize[layout];
                }
            }
            content          += GapTotal(box);

            float visible     = box->ComputedSize[layout] - PadStart(box, layout) - PadEnd(box, layout);
            float max_scroll  = content - visible;
            if (max_scroll < 0.f)
            {
                max_scroll = 0.f;
            }

            ZUIPersistentState* ps = ZUIStateGetOrInsert(&ctx->StateStore, box->Key);
            if (ps)
            {
                if (layout == (int) ZUIAxis::X)
                {
                    ps->MaxScrollX = max_scroll;
                }
                else
                {
                    ps->MaxScrollY = max_scroll;
                }
            }
        }
    }

} // namespace ZEngine::UI
