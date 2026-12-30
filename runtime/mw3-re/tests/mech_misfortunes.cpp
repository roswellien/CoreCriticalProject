#include "mech_misfortunes.h"

#include "mech3/mech.h"
#include "mech3/mech_parts.h"

void strike(mech3::Mech& mech, Misfortune misfortune) {
  constexpr int kLeft = 0;
  constexpr int kForward = 3, kBackward = 4;  // Mech::knocked_down
  switch (misfortune) {
    case Misfortune::kLegHit:
      mech.legs[kLeft]->set_armor(0.0f, 0);
      mech.legs[kLeft]->set_internal(0.5f, 0);
      break;
    case Misfortune::kLimp:
      mech.start_limp(kLeft, false);
      break;
    case Misfortune::kFallForward:
      mech.knocked_down(kForward);
      break;
    case Misfortune::kFallBackward:
      mech.knocked_down(kBackward);
      break;
    case Misfortune::kEngineHit:
      mech.set_max_speed(mech.max_speed * 0.85f);
      break;
    case Misfortune::kOverheat:
      mech.heat = 1.6f;
      break;
    case Misfortune::kLoseLeftArm:
      mech.arms[kLeft]->set_internal(0.0f, 0);
      break;
    case Misfortune::kLoseLeftLeg:
      mech.legs[kLeft]->set_internal(0.0f, 0);
      break;
    case Misfortune::kTorsoNearlyGone:
      for (size_t i = 0; i < znet::kTorsoArmourSections; ++i) {
        mech.torso->set_armor(0.0f, static_cast<int>(i));
      }
      for (size_t i = 0; i < znet::kTorsoStructureSections; ++i) {
        mech.torso->set_internal(0.02f, static_cast<int>(i));
      }
      break;
    case Misfortune::kDestroyed:
      mech.torso->destroy(0, 1);
      break;
  }
}

void make_whole(znet::DedicatedMechState* state) {
  constexpr float kMadCatTopSpeed = 22.502f;
  state->damage.armour.fill(255);
  state->damage.structure.fill(255);
  state->top_speed = kMadCatTopSpeed;
}
