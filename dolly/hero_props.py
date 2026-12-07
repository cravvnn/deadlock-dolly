"""Hero extra props: curated stock props a placed hero can hold.

Each entry names a hero's model folder, the drawer label, the stock prop model
(verified in the build-6891 ``pak01_dir.vpk``), the attach point it rides on
(``rig_pose.ATTACH_POINTS``) and its offset in that bone's frame. The id is
the tuple index and travels on the wire (action 179), so the table only ever
grows at the end. Any placed character may hold any entry; ``props_for``
names only a hero's own signature props. It mirrors ``kHeroProps`` in
``native/src/dolly_rig_appearance.cpp`` exactly (``tests/test_rig_appearance.py``
compares them).

Pure: no I/O, no engine access.
"""
from __future__ import annotations

from dataclasses import dataclass

from .rig_pose import ATTACH_POINTS, model_key


@dataclass(frozen=True)
class HeroProp:
    hero: str
    label: str
    model: str
    point: str
    position: tuple[float, float, float] = (3.0, 0.0, 0.0)
    angles: tuple[float, float, float] = (0.0, 0.0, 0.0)
    scale: float = 1.0


_BEBOP = "models/heroes_staging/bebop/"
_BILLY = "models/heroes_wip/punkgoat/"

HERO_PROPS = (
    HeroProp(_BEBOP, "Hook Hand", _BEBOP + "bebop_hand_projectile.vmdl_c", "hand_R",
             (2.0, 0.0, 0.0)),
    HeroProp(_BEBOP, "Sticky Bomb", _BEBOP + "bebop_sticky_bomb.vmdl_c", "hand_L",
             (4.0, 0.0, 0.0)),
    HeroProp(_BILLY, "Chain", _BILLY + "punkgoat_chain.vmdl_c", "hand_L"),
    HeroProp(_BILLY, "Nail", _BILLY + "punkgoat_nail.vmdl_c", "hand_R"),
    HeroProp(_BILLY, "Bat Base", _BILLY + "punkgoat_bat_base.vmdl_c", "hand_R"),
    HeroProp("models/heroes_staging/astro/", "Hat",
             "models/heroes_staging/astro/astro_hat.vmdl_c", "head", (0.0, 0.0, 0.0)),
    HeroProp("models/heroes_staging/chrono/", "Hourglass",
             "models/heroes_staging/chrono/chrono_hourglass.vmdl_c", "hand_L"),
    HeroProp("models/heroes_staging/shiv/", "Dagger",
             "models/heroes_staging/shiv/shiv_dagger_model.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/chessmaster/", "Knight Shield",
             "models/heroes_wip/chessmaster/chessmaster_knightshield.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/doorman_v2/", "Bell",
             "models/heroes_wip/doorman/doorman_bell.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/bookworm/", "Sword",
             "models/heroes_wip/bookworm/bookworm_sword.vmdl_c", "hand_R"),
    HeroProp("models/heroes_wip/bookworm/", "Shield",
             "models/heroes_wip/bookworm/bookworm_shield.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/werewolf/", "Bottle",
             "models/heroes_wip/werewolf/werewolf_bottle.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/werewolf/", "Bola",
             "models/heroes_wip/werewolf/werewolf_bola.vmdl_c", "hand_R"),
    HeroProp("models/heroes_wip/nurse/", "Ampoule",
             "models/heroes_wip/nurse/nurse_ampoule.vmdl_c", "hand_R"),
    HeroProp("models/heroes_wip/nurse/", "Leech Jar",
             "models/heroes_wip/nurse/nurse_leech_jar.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/ratking/", "Pizza",
             "models/heroes_wip/ratking/ratking_pizza_prop.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/ratking/", "Grenade",
             "models/heroes_wip/ratking/ratking_grenade.vmdl_c", "hand_R"),
    HeroProp("models/heroes_wip/mcginnis/", "Canister",
             "models/heroes_wip/mcginnis/healing_canister/healing_canister.vmdl_c", "hand_L"),
    HeroProp("models/heroes_staging/archer/", "Arrow",
             "models/heroes_staging/archer/archer_arrow.vmdl_c", "hand_R"),
    HeroProp("models/heroes_wip/familiar/", "Pillow",
             "models/heroes_wip/familiar/familiar_pillow.vmdl_c", "hand_L"),
    HeroProp("models/heroes_wip/baba/", "Pigeon",
             "models/heroes_wip/baba/baba_pigeon.vmdl_c", "hand_L"),
    # Universal props (hero ""): never offered as anyone's signature prop, but
    # any character can be given one from the drawer's Give Prop / Weapon list.
    HeroProp("", "Haze Dagger", "models/abilities/haze_dagger_model.vmdl_c", "hand_L"),
    HeroProp("", "Riot Shield", "models/weapons/shieldguy/shieldguy_shield.vmdl_c", "hand_L"),
    HeroProp("", "Frag Grenade", "models/weapons/grenade/grenade.vmdl_c", "hand_R"),
    HeroProp("", "Vindicta Drone", "models/weapons/hornet/hornet_drone.vmdl_c", "head",
             (0.0, 0.0, 0.0)),
    HeroProp("", "Abrams Tome",
             "models/heroes_staging/atlas_detective_v2/book_fx_model.vmdl_c", "hand_L"),
)
assert all(prop.point in ATTACH_POINTS for prop in HERO_PROPS)


def props_for(model) -> tuple[int, ...]:
    """The ids of the signature props offered for a character ``model`` (either
    slash, any case, with or without ``_c``), in table order. Universal props
    (empty ``hero``) are nobody's signature prop."""
    key = model_key(model)
    return tuple(index for index, prop in enumerate(HERO_PROPS)
                 if prop.hero and key.startswith(prop.hero) and len(key) > len(prop.hero)
                 and key != model_key(prop.model))


def can_hold(model, identity) -> bool:
    """Whether a character ``model`` may be given entry ``identity``: any
    valid entry except a copy of the model itself (a prop placed alone that
    happens to be in a hero folder never holds itself)."""
    if isinstance(identity, bool) or not isinstance(identity, int) \
            or not 0 <= identity < len(HERO_PROPS):
        return False
    return model_key(model) != model_key(HERO_PROPS[identity].model)


def is_prop_model(identity: int, model) -> bool:
    """Whether ``model`` is the stock model of entry ``identity``."""
    return 0 <= identity < len(HERO_PROPS) \
        and model_key(model) == model_key(HERO_PROPS[identity].model)


__all__ = ["HERO_PROPS", "HeroProp", "can_hold", "is_prop_model", "props_for"]
