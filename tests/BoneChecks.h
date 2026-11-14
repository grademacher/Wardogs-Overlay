#pragma once
// Geometric bone classification against the two live skeleton families captured
// 2026-11-13 (via --dump-skeletons full). The 356-bone family must reproduce
// the hand-verified FallbackBones table exactly; the 448 family must produce
// the chain-derived table identified by the dump analysis (the fixed table
// scrambles limbs on this family — the live "off skeletons" defect).
#include "AnchorsChecks.h"
#include "fixtures/SkeletonTables.h"

namespace OptimizationTests {
namespace BoneTests {

inline void BoneChecks() {
    auto run=[](const std::vector<SkeletonFixture::Bone>& bones,std::array<int,22>& selected){
        std::vector<int> parents;std::vector<Wardogs::Vector> ref;
        for(const auto& b:bones){parents.push_back(b.parent);ref.push_back({b.x,b.y,b.z});}
        return Wardogs::ClassifyBones(parents,ref,selected);
    };
    {
        std::array<int,22> selected{};
        Check(run(SkeletonFixture::Skel356,selected),"356-bone family rejected");
        Check(selected==Wardogs::FallbackBones,"356-bone family does not reproduce the verified fallback table");
    }
    {
        // Chain-derived 448 table.
        const std::array<int,22> expected{9,7,6,4,2,1,394,395,396,397,158,159,160,170,364,365,366,367,216,217,218,228};
        std::array<int,22> selected{};
        Check(run(SkeletonFixture::Skel448,selected),"448-bone family rejected");
        for(int i=0;i<22;++i)Check(selected[i]==expected[i],"448-bone family limb mapping mismatch");
    }
    {
        // Garbage inputs must fail cleanly, never misclassify. A partial but
        // coherent table may classify a subset (invalid slots stay -1); a
        // table too small to be a humanoid must be rejected outright.
        std::array<int,22> selected{};
        const std::vector<SkeletonFixture::Bone> tiny(SkeletonFixture::Skel356.begin(),SkeletonFixture::Skel356.begin()+12);
        Check(!run(tiny,selected),"tiny table accepted");
        const std::vector<SkeletonFixture::Bone> truncated(SkeletonFixture::Skel356.begin(),SkeletonFixture::Skel356.begin()+100);
        Check(run(truncated,selected),"coherent partial table rejected");
        Check(selected[0]==9&&selected[5]==1&&selected[6]<0,"partial table should map core and leave legs unknown");
        auto broken=SkeletonFixture::Skel356;broken[5].parent=99; // violates parent<i invariant
        Check(!run(broken,selected),"corrupt parent table accepted");
        auto scrambled=SkeletonFixture::Skel356;std::swap(scrambled[3],scrambled[120]); // breaks core chain
        Check(!run(scrambled,selected),"broken core chain accepted");
    }
    std::cout<<"PASS: geometric bone classification on both live skeleton families plus rejection paths\n";
}
}
}
