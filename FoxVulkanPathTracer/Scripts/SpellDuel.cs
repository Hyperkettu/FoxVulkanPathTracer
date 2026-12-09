using System;
using System.Collections.Generic;
using System.Numerics;
using Fox;

// The enchanted forest's spell duel: the O key plays the cutscene (when no other cutscene is playing). The cutscene
// moves the camera and plays the two foxes' clips (Angry, Yelling, CastingSpell, Dying); this script adds the spell on
// the cutscene's script events:
//   Charge: magic gathers in the caster's right hand (and follows it)
//   Cast:   a stream of sparks shoots from the hand to the victim's chest, reaching it in boltTime seconds; where it
//           lands, a burst of sparks and a flash (emitters stay put: one moved every frame would not show its particles)
// Everything it made is taken away when the cutscene ends (played out, stopped or skipped).
public class SpellDuel : Script
{
    public string cutscene = "Spell duel";
    public string caster = "Repyh";
    public string victim = "Fake Repyh";
    public string hand = "Hand.R";            // The caster's joint the spell leaves from
    public string chestJoint = "Chest";       // The victim's joint it hits
    public float boltTime = 0.6f;             // Seconds from the hand to the victim (the cutscene's Dying event waits for it)
    public string chargeEffect = "Magic";
    public string boltEffect = "Magic";       // The bolt (shot as a stream) and the flash where it lands
    public string hitEffect = "Sparks";
    public string color = "0.55,0.25,1.0";    // The spell's colour (r,g,b)
    public string color2 = "0.2,0.85,1.0";    // Its second colour
    public float brightness = 3.0f;           // Of its sparks (much brighter and the tone curve turns them white)

    private Entity casterEntity, victimEntity;
    private Entity charge, bolt;
    private float boltAge = -1.0f;
    private readonly List<(Entity effect, float until)> temporary = new List<(Entity, float)>();
    private float clock;

    public override void OnStart()
    {
        casterEntity = Entity.Find(caster);
        victimEntity = Entity.Find(victim);
        if (!casterEntity.IsValid || !victimEntity.IsValid)
            Debug.Log($"SpellDuel: no '{caster}' or '{victim}' in the scene");
    }

    public override void OnUpdate(float deltaTime)
    {
        clock += deltaTime;
        // O: the duel, unless a cutscene plays (while one blocks input no keys come here anyway)
        if (Input.GetKeyDown(Key.O) && !Cutscenes.IsPlaying())
        {
            if (!Cutscenes.Play(cutscene)) Debug.Log($"SpellDuel: no cutscene '{cutscene}'");
        }

        // The charge stays in the hand
        if (charge.IsValid) charge.Position = HandPosition();

        // The bolt on its way: when its first sparks reach the chest, the hit
        if (bolt.IsValid && boltAge >= 0.0f)
        {
            boltAge += deltaTime;
            if (boltAge >= boltTime) Hit(ChestPosition());
        }

        // Effects that have had their time
        for (int i = temporary.Count - 1; i >= 0; i--)
        {
            if (clock < temporary[i].until) continue;
            if (temporary[i].effect.IsValid) temporary[i].effect.Destroy();
            temporary.RemoveAt(i);
        }
    }

    public override void OnCutsceneEvent(string name, string playing)
    {
        if (playing != cutscene) return;
        if (name == "Charge")
        {
            Clear();
            // Sparks gathering and swirling in the hand, lighting it
            charge = Spawn(chargeEffect, HandPosition(), ("rate", "220"), ("speed", "0.15"), ("lifetime", "0.5"), ("size", "0.09"),
                ("spread", "0.1"), ("vortex", "8"), ("lightIntensity", "6"));
        }
        else if (name == "Cast")
        {
            if (charge.IsValid) charge.Destroy();
            charge = default;
            // A stream of sparks shot from the hand at the chest, each one reaching it as its life ends
            Vector3 from = HandPosition(), to = ChestPosition();
            float distance = Math.Max(Vector3.Distance(from, to), 0.1f), time = Math.Max(boltTime, 0.05f);
            Vector3 direction = (to - from) / distance;
            bolt = Spawn(boltEffect, from, ("effect", "\"custom\""), ("shape", "\"sphere\""), ("shapeSize", "[0.04,0.04,0.04]"),
                ("direction", Json(direction)), ("cone", "2.5"), ("speed", Json(distance / time)), ("speedVariation", "0.08"),
                ("lifetime", Json(time)), ("lifeVariation", "0"), ("rate", "500"), ("maxParticles", "800"), ("size", "0.1"),
                ("sizeVariation", "0.4"), ("gravity", "0"), ("drag", "0"), ("turbulence", "0"), ("windSpeed", "0"), ("lightIntensity", "10"));
            boltAge = 0.0f;
        }
    }

    public override void OnCutsceneEnd(string ended, bool skipped)
    {
        if (ended == cutscene) Clear();
    }

    public override void OnStop() => Clear();

    private void Hit(Vector3 at)
    {
        // The stream keeps going a moment (what is in the air still arrives), then stops
        if (bolt.IsValid) temporary.Add((bolt, clock + 0.35f));
        bolt = default;
        boltAge = -1.0f;
        // Sparks thrown out, and a flash of light in the spell's colour
        Entity sparks = Spawn(hitEffect, at, ("size", "0.09"), ("speed", "5"), ("spread", "0.3"), ("lifetime", "1.0"), ("burst", "90"));
        if (sparks.IsValid) sparks.Particles.Burst(90);
        temporary.Add((sparks, clock + 2.5f));
        Entity flash = Spawn(boltEffect, at, ("rate", "0"), ("speed", "0.6"), ("spread", "0.35"), ("lifetime", "0.6"), ("size", "0.18"),
            ("maxParticles", "400"), ("lightIntensity", "18"));
        if (flash.IsValid) flash.Particles.Burst(220);
        temporary.Add((flash, clock + 0.9f));
    }

    // An effect in the spell's colours (a glow bright enough to be seen, not so bright the tone curve bleaches it white),
    // with some of its settings changed: (setting, JSON value)
    private Entity Spawn(string effect, Vector3 position, params (string setting, string json)[] settings)
    {
        Entity e = Effects.Spawn(effect, position);
        if (!e.IsValid)
        {
            Debug.Log($"SpellDuel: no effect '{effect}'");
            return e;
        }
        var particles = e.Particles;
        particles.SetJson("color", "[" + color + "]");
        particles.SetJson("color2", "[" + color2 + "]");
        particles.Set("brightness", brightness);
        particles.Set("light", true);
        foreach (var (setting, json) in settings) particles.SetJson(setting, json);
        return e;
    }

    private static string Json(float value) => value.ToString(System.Globalization.CultureInfo.InvariantCulture);
    private static string Json(Vector3 v) => "[" + Json(v.X) + "," + Json(v.Y) + "," + Json(v.Z) + "]";

    private Vector3 HandPosition()
    {
        if (casterEntity.IsValid && casterEntity.Animator.GetJoint(hand, out Vector3 p, out _)) return p;
        return casterEntity.Position + casterEntity.Forward * 0.4f + Vector3.UnitY * 1.0f;
    }

    private Vector3 ChestPosition()
    {
        if (victimEntity.IsValid && victimEntity.Animator.GetJoint(chestJoint, out Vector3 p, out _)) return p;
        return victimEntity.Position + Vector3.UnitY * 1.0f;
    }

    private void Clear()
    {
        if (charge.IsValid) charge.Destroy();
        if (bolt.IsValid) bolt.Destroy();
        charge = bolt = default;
        boltAge = -1.0f;
        foreach (var (effect, _) in temporary) if (effect.IsValid) effect.Destroy();
        temporary.Clear();
    }
}
