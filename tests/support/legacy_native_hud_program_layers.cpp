#include "legacy_native_hud_program_layers.h"
#include "../../apps/show_host/overlay/host_hud_blitter.h"

using namespace kirakara::show::win32;
namespace {
bool overlaps(const HostHudFrame& a,const HostHudFrame& b) {
    return a.visible && b.visible && a.x<b.x+b.width && b.x<a.x+a.width
        && a.y<b.y+b.height && b.y<a.y+a.height;
}
}
struct LegacyNativeHudProgramLayers::Impl {
    struct Tile {
        ProgramRegion region;
        std::array<HostHudBlitter,2> blitters;
        std::array<HostHudFrame,2> previous;
        std::uint64_t program_revision{};
        const RecordedDrawing* program{};
        bool valid{};
    };
    std::array<Tile,2> tiles;
    const void* domain{};
    std::uint64_t compositions{};
};
LegacyNativeHudProgramLayers::LegacyNativeHudProgramLayers() : impl_(std::make_unique<Impl>()) {}
LegacyNativeHudProgramLayers::~LegacyNativeHudProgramLayers() = default;
void LegacyNativeHudProgramLayers::reset() { impl_=std::make_unique<Impl>(); }
std::uint64_t LegacyNativeHudProgramLayers::compositions() const noexcept { return impl_->compositions; }
bool LegacyNativeHudProgramLayers::apply(const UnifiedStageProgramDrawing& program,HostHudLayers& layers) {
    if (!program.valid()) return false;
    const auto domain=program.resource_domain->resource_domain_identity();
    if(impl_->domain!=domain) { reset(); impl_->domain=domain; }
    const std::array low{layers.announcement,layers.card};
    std::array compose{false,false};
    for(std::size_t i=0;i<low.size();++i) {
        const auto& frame=low[i];
        compose[i]=frame.visible && program.foreground->intersects(float(frame.x),float(frame.y),
            float(frame.width),float(frame.height));
    }
    // Opaque regional patches include both low layers. Intersecting patches
    // must use the same composition, including during a full-width strip fade.
    if(overlaps(low[0],low[1]) && (compose[0]||compose[1])) compose.fill(true);
    for(std::size_t i=0;i<low.size();++i) {
        if(!compose[i]) continue;
        auto& tile=impl_->tiles[i];
        bool changed=!tile.valid || tile.program!=program.foreground
            || tile.program_revision!=program.foreground->revision()
            || !tile.previous[i].same_pixels(low[i]);
        for(std::size_t j=0;j<low.size();++j) if(j!=i && !tile.previous[j].same_pixels(low[j]))
            changed |= overlaps(tile.previous[j],low[i]) || overlaps(low[j],low[i]);
        if(changed) {
            struct Draw { Impl::Tile* tile; const std::array<HostHudFrame,2>* frames; } draw{&tile,&low};
            const auto underlay=[](void* context,void* user) {
                auto& d=*static_cast<Draw*>(user);
                for(std::size_t j=0;j<d.frames->size();++j)
                    if(!d.tile->blitters[j].draw(context,(*d.frames)[j],nullptr,true)) return false;
                return true;
            };
            tile.valid=false;
            const auto& frame=low[i];
            if(!tile.region.compose(*program.resource_domain,program.background,*program.foreground,
                    {frame.x,frame.y,frame.width,frame.height},underlay,&draw)) return false;
            tile.previous=low; tile.program_revision=program.foreground->revision();
            tile.program=program.foreground;tile.valid=true;
            ++impl_->compositions;
        }
        auto& output=i==0?layers.announcement:layers.card;
        output.texture=tile.region.texture(); output.revision=tile.region.revisions(); output.opacity=1;
    }
    return true;
}
