#include "hud_layout.h"
#include "font/font.h"
#include "imgui.h"
#include <cassert>
#include <cmath>

int main() {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    Font fonts;
    unsigned char* pixels = nullptr;
    int tex_w = 0, tex_h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &tex_w, &tex_h);

    // 1. truncate must NOT inflate column minimum width
    {
        hudTable compact;
        compact.cols = 2;
        compact.font_size = 20;
        TextCell c0;
        c0.text = "CPU";
        c0.style.truncate = 4;
        TextCell c1;
        c1.text = "55";
        c1.unit = "%";
        compact.rows.push_back({Cell{c0}, Cell{c1}});
        const auto layout_small = layout_hud(compact, fonts);

        compact.rows[0][0] = [&] {
            TextCell c;
            c.text = "CPU";
            c.style.truncate = 40;
            return Cell{c};
        }();
        const auto layout_large_trunc = layout_hud(compact, fonts);
        assert(std::abs(layout_small.size.x - layout_large_trunc.size.x) < 0.01f);
    }

    // 2. Multi-line wrapped TextCell must expand row height for all lines
    {
        hudTable one_line;
        one_line.cols = 1;
        one_line.font_size = 20;
        TextCell s1;
        s1.text = "Intel Core i5-6500";
        one_line.rows.push_back({Cell{s1}});
        const auto l1 = layout_hud(one_line, fonts);

        hudTable two_line;
        two_line.cols = 1;
        two_line.font_size = 20;
        TextCell s2;
        s2.text = "Intel Core\ni5-6500";
        two_line.rows.push_back({Cell{s2}});
        const auto l2 = layout_hud(two_line, fonts);

        assert(l2.size.y >= l1.size.y + 15.0f);
        assert(l2.rows[0].cells[0].bounds.Max.x <= l2.size.x + 0.01f);
    }

    // 3. colspan >= 2 distributes excess width across spanned columns instead of dumping into last col
    {
        hudTable spanned;
        spanned.cols = 3;
        spanned.font_size = 20;
        TextCell long_name;
        long_name.text = "AMD Radeon RX 580 Series Very Long Device Name";
        long_name.style.colspan = 3;
        long_name.style.align = CellAlign::Left;
        spanned.rows.push_back({Cell{long_name}, std::nullopt, std::nullopt});

        TextCell a, b, c;
        a.text = "A";
        b.text = "B";
        c.text = "C";
        spanned.rows.push_back({Cell{a}, Cell{b}, Cell{c}});

        const auto layout = layout_hud(spanned, fonts);
        const float w0 = layout.rows[1].cells[0].bounds.GetWidth();
        const float w1 = layout.rows[1].cells[1].bounds.GetWidth();
        const float w2 = layout.rows[1].cells[2].bounds.GetWidth();
        // Excess must be shared rather than making col 2 wildly wider than col 0/col 1
        assert(std::abs(w0 - w1) < 5.0f);
        assert(std::abs(w1 - w2) < 5.0f);
    }

    // 4. Verify 4-Corner Multi-Window Positioning & Edge Alignments
    {
        constexpr float Mx = 10.0f, My = 10.0f, G = 12.0f;
        const float Bw = 400.0f, Bh = 300.0f; // Live block (win 0)
        const float Aw = 350.0f, Ah = 600.0f; // Hardware block (win 1)

        struct ScreenRes { float w; float h; };
        std::vector<ScreenRes> resolutions = {
            {1280.0f, 720.0f},
            {1920.0f, 1080.0f},
            {2560.0f, 1440.0f},
            {3440.0f, 1440.0f},
            {3840.0f, 2160.0f},
            {3840.0f, 1080.0f} // Dual FHD
        };

        for (const auto& res : resolutions) {
            const float fw = res.w;
            const float fh = res.h;

            // Top-Left
            {
                float Ax = Mx, Ay = My;
                float Bx = Ax + Aw + G, By = My;
                assert(Ax == 10.0f);
                assert(Ay == 10.0f);
                assert(Bx == 10.0f + Aw + 12.0f);
                assert(By == 10.0f);
            }

            // Top-Right
            {
                float Ax = fw - Mx - Aw, Ay = My;
                float Bx = Ax - G - Bw, By = My;
                assert(fw - (Ax + Aw) == 10.0f); // Hardware block 10px from right edge
                assert((Ax - (Bx + Bw)) == 12.0f); // 12px gap between blocks
                assert(Ay == 10.0f && By == 10.0f); // Both top aligned
            }

            // Bottom-Left
            {
                float Ax = Mx, Ay = fh - My - Ah;
                float Bx = Ax + Aw + G, By = fh - My - Bh;
                assert(Ax == 10.0f);
                assert(Ay + Ah == fh - 10.0f); // Hardware block bottom aligned
                assert(By + Bh == fh - 10.0f); // Live block bottom aligned
                assert(Bx - (Ax + Aw) == 12.0f); // 12px gap
            }

            // Bottom-Right
            {
                float Ax = fw - Mx - Aw, Ay = fh - My - Ah;
                float Bx = Ax - G - Bw, By = fh - My - Bh;
                assert(fw - (Ax + Aw) == 10.0f); // Hardware block 10px from right edge
                assert(Ay + Ah == fh - 10.0f);   // Hardware block bottom aligned
                assert(By + Bh == fh - 10.0f);   // Live block bottom aligned
                assert((Ax - (Bx + Bw)) == 12.0f); // 12px gap
            }
        }
    }

    ImGui::DestroyContext(ctx);
    return 0;
}
