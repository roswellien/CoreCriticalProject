<?php
/**
 * Template Name: Weapons Check
 *
 * The MechWarrior 3 weapons.json and world (gamez) checks: the tools are assets/js/weapon-check.js and
 * assets/js/gamez-check.js with assets/css/weapon-check.css, enqueued for this template only (functions.php). It reads the files in the browser; nothing is uploaded or kept.
 * Source: mech3-re, tools/weapon-patch/web/.
 */
get_header();
?>
<header class="hero slim">
  <div class="wrap">
    <div>
      <h1 class="display text"><?php the_title(); ?></h1>
      <p>For MechWarrior 3 1.2 modders. Give it the weapons.json you made with mech3ax's unzbd, and it says what's wrong,
        on which line, and what it does in the game. Add your weapon-rows.txt and the Mech3Msg.dll you play with to check
        your mech-lab rows too, and sounds.zrd.json from the same reader.zbd to check the sound names.</p>
    </div>
  </div>
</header>

<main id="content" class="wrap">
  <?php
  while ( have_posts() ) :
	  the_post();
	  if ( trim( get_the_content() ) ) :
		  ?>
    <div class="prose"><?php the_content(); ?></div>
		  <?php
	  endif;
  endwhile;
  ?>
  <div id="weapon-check"><p>This check needs JavaScript.</p></div>
  <h2 class="display" id="world">World files (gamez and anim)</h2>
  <p>Give it the zips unzbd writes for a world's gamez.zbd and anim.zbd (or their folders, or one folder holding
    them), and weapons.json if you changed the weapons. It checks what rezbd doesn't: every index points at
    something that exists, each parent and child list agrees, the chain of free node slots never reaches a node in use,
    every node an animation names is in that world (an anim.zbd beside a world without its nodes crashes the mission as
    it starts), and every animation and model a weapon names is there.</p>
  <div id="gamez-check"><p>This check needs JavaScript.</p></div>
</main>
<?php
get_footer();
