#pragma once
// Full-frame allocations are checked before a photo job changes the viewport.
// A tiled GPU readback still needs CPU pixels; one pass for opaque backgrounds,
// two for transparency, and one preallocated final image (no late full copies).
#include "core/Image.h"
#include <Image_AlienPixMap.hxx>
#include <Standard_Failure.hxx>
#include <algorithm>
#include <new>
#include <optional>
#include <utility>

namespace bz::render {
struct PhotoBuffers {
    Image_AlienPixMap pictures[2];
    Image result;

    static bool Accepts(int width,int height) {
        constexpr std::size_t maxPixels=7680u*4320u; // includes current 4K and 8K UHD, not arbitrary enormous dimensions
        return width>=16 && height>=16 && width<=8192 && height<=8192 &&
               static_cast<std::size_t>(width)*static_cast<std::size_t>(height)<=maxPixels;
    }
    void Clear() {
        for (auto& p:pictures) p.Clear();
        result=Image{};
    }
    static bool ValidMap(const Image_AlienPixMap& p,int width,int height) {
        return !p.IsEmpty() && p.Data()!=nullptr && p.SizeX()==static_cast<std::size_t>(width) &&
            p.SizeY()==static_cast<std::size_t>(height) && p.SizePixelBytes()==4 &&
            p.SizeRowBytes()>=static_cast<std::size_t>(width)*4 &&
            (p.Format()==Image_Format_RGBA || p.Format()==Image_Format_BGRA);
    }
    bool Prepare(int width,int height,bool transparent) {
        Clear();
        if (!Accepts(width,height)) return false;
        try {
            for (int i=0;i<(transparent?2:1);++i) {
                auto& p=pictures[i]; p.SetTopDown(true);
                if (!p.InitZero(Image_Format_RGBA,static_cast<std::size_t>(width),static_cast<std::size_t>(height)) ||
                    !ValidMap(p,width,height)) { Clear(); return false; }
            }
            result.width=width; result.height=height;
            result.rgba.resize(static_cast<std::size_t>(width)*static_cast<std::size_t>(height)*4);
            return true;
        } catch (const Standard_Failure&) { Clear(); return false; }
          catch (const std::bad_alloc&) { Clear(); return false; }
    }
    std::optional<Image> Finish(bool transparent) {
        const int width=result.width,height=result.height;
        if (!Accepts(width,height) || result.rgba.size()!=static_cast<std::size_t>(width)*static_cast<std::size_t>(height)*4 ||
            !ValidMap(pictures[0],width,height) || (transparent && !ValidMap(pictures[1],width,height))) {
            Clear(); return std::nullopt;
        }
        const bool blackBGRA=pictures[0].Format()==Image_Format_BGRA;
        const bool whiteBGRA=transparent && pictures[1].Format()==Image_Format_BGRA;
        for(int y=0;y<height;++y) {
            const auto* black=pictures[0].Row(static_cast<std::size_t>(y));
            const auto* white=transparent?pictures[1].Row(static_cast<std::size_t>(y)):nullptr;
            auto* out=result.rgba.data()+static_cast<std::size_t>(y)*static_cast<std::size_t>(width)*4;
            for(int x=0;x<width;++x,black+=4,out+=4) {
                out[0]=black[blackBGRA?2:0]; out[1]=black[1]; out[2]=black[blackBGRA?0:2]; out[3]=255;
                if(transparent) {
                    const int diff=(white[whiteBGRA?2:0]-out[0]+white[1]-out[1]+white[whiteBGRA?0:2]-out[2])/3;
                    const int alpha=std::clamp(255-diff,0,255);
                    for(int c=0;c<3;++c) out[c]=alpha>0?static_cast<std::uint8_t>(std::min(255,out[c]*255/alpha)):0;
                    out[3]=static_cast<std::uint8_t>(alpha); white+=4;
                }
            }
        }
        Image complete=std::move(result);
        Clear();
        return std::optional<Image>(std::move(complete));
    }
};
}
